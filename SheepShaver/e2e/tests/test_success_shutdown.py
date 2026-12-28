"""Offline controls at the runners' real journey, shutdown, and teardown boundaries."""
import json
import signal
from types import SimpleNamespace

import pytest

import run_fc_discover as fractal
import run_finder_open_smoke as finder
import run_guest_layout_fidelity as layout
import run_installed_target_check as installed
import run_newworld_virtual_memory as vm
from sse2e.process_census import Process


class OwnedGuest:
    def __init__(self):
        self.events = []
        self.returncode = None
        self.shutdown_code = 0

    def start(self):
        self.events.append("start")

    def poll(self):
        return self.returncode

    def is_running(self):
        return self.poll() is None

    def attach_console(self, *, timeout=15.0, legacy_port=5900):
        return self._open_vnc(port=legacy_port)

    def request_shutdown(self):
        assert self.is_running()
        self.events.append("guest-shutdown")

    def wait(self, timeout):
        self.events.append("wait")
        if self.is_running():
            self.returncode = self.shutdown_code
        return self.returncode

    def terminate(self):
        if self.is_running():
            self.events.append("host-terminate")
            self.returncode = -signal.SIGTERM

    def log_text(self):
        if self.returncode == 0:
            return "Shutdown complete.\nPPC-JIT-A64: session finished\n"
        return "owned boot log"


class GuestUI:
    def __init__(self, guest):
        self.guest = guest

    def close(self, **kwargs):
        self.guest.events.append("vnc-close")

    def click(self, *args):
        pass

    def type_text(self, *args):
        pass

    def key(self, *args):
        pass

    def capture(self, *args):
        pass


@pytest.mark.parametrize("runner,outcome", [
    (runner, outcome) for runner in (fractal, finder, layout)
    for outcome in ("success", "failure", "exception", "shutdown-timeout",
                    "cleanup-verdict", "cleanup-exception")
] + [(fractal, outcome) for outcome in (
    "stale-app", "stale-ui", "no-markers", "no-ready", "power-fractal", "wrong-creator")]
  + [(runner, outcome) for runner in (finder, layout)
     for outcome in ("client-exception", "cleanup-after-success")])
def test_direct_runner_shutdown_follows_guest_journey(monkeypatch, tmp_path, capsys, runner, outcome):
    guest = OwnedGuest()
    if outcome == "shutdown-timeout":
        guest.shutdown_code = None
    fixture = tmp_path / "fixture.dsk"
    fixture.write_bytes(b"synthetic disk")
    assets = SimpleNamespace(rom="sample", disk=fixture, appsdisk=fixture, iso=fixture,
                             finderdisk=fixture)
    monkeypatch.setenv("NS_UI_DUMP_DIR", str(tmp_path))
    monkeypatch.setenv("NS_VNC_INPUT_TRACE", "0")
    monkeypatch.setattr(runner, "HERE", tmp_path)
    monkeypatch.setattr(runner.tempfile, "mkdtemp", lambda **kw: str(tmp_path))
    monkeypatch.setattr(runner.time, "sleep", lambda seconds: None)
    monkeypatch.setattr(runner.disk, "render_prefs", lambda *a, **k: tmp_path / "test.prefs")
    monkeypatch.setattr(runner.disk, "copy_pristine", lambda *a: fixture)
    monkeypatch.setattr(runner.runner, "preflight", lambda *a, **k: None)
    monkeypatch.setattr(runner.runner, "Runner", lambda **kw: guest)

    def close_client(event):
        guest.events.append(event)
        if outcome == "client-exception":
            raise OSError("secondary client close failure")

    def terminate():
        guest.events.append("terminate-attempt")
        OwnedGuest.terminate(guest)
        if outcome.startswith("cleanup-"):
            raise OSError("secondary cleanup failure")

    def open_vnc(**kwargs):
        guest.events.append("vnc-open")
        client = GuestUI(guest)
        client.close = lambda **kw: close_client("vnc-close")
        return client

    monkeypatch.setattr(guest, "terminate", terminate)
    if runner is layout:
        monkeypatch.setenv("NS_E2E_CONSOLE_TRANSPORT", "shm")

        def native_console(*, console_transport):
            assert console_transport == "shm"
            return open_vnc()

        monkeypatch.setattr(guest, "attach_console", native_console)
    else:
        guest._open_vnc = lambda **kw: runner.Vnc(**kw)
        monkeypatch.setattr(runner, "Vnc", open_vnc)
    receipts = []
    monkeypatch.setattr(runner.fast_path, "receipts",
                        lambda text, **kw: receipts.append(text) or {"captured": True})

    def fail_or(value):
        if outcome in ("exception", "cleanup-exception", "client-exception"):
            raise RuntimeError("guest journey went wrong")
        return value

    if runner is layout:
        monkeypatch.setattr(layout, "Runner", lambda **kw: guest)
        monkeypatch.setattr(layout.config, "resolve_assets", lambda: assets)
        monkeypatch.setattr(layout.config, "require_asset", lambda *a: None)
        clone = tmp_path / "clone.dsk"
        clone.write_bytes(b"synthetic clone")
        monkeypatch.setattr(layout.disk, "copy_pristine", lambda *a: clone)

        def inspect(path):
            assert path == clone and not guest.events
            return layout.layout_fidelity.FixtureEvidence(
                "bare-hfs", layout.layout_fidelity.FIXTURE_SIZE, "emu  mac", "8.6", (0, 19))

        monkeypatch.setattr(layout.layout_fidelity, "inspect_fixture", inspect)
        monkeypatch.setattr(layout.drive, "_await_boot_ready", lambda *a: True)
        monkeypatch.setattr(layout.drive, "_await_ready", lambda *a: True)

        def prepare(*args):
            if outcome in ("failure", "cleanup-verdict"):
                raise TimeoutError("no Finder menu")

        monkeypatch.setattr(layout, "_prepare_desktop", prepare)
        monkeypatch.setattr(layout, "_new_folder", lambda *a: None)
        monkeypatch.setattr(layout, "_request_swiss_german", lambda *a: fail_or({}))
        draws = iter([0, 1])
        monkeypatch.setattr(layout.secrets, "randbelow", lambda n: next(draws))

        def names(path):
            assert path == clone
            if not guest.events:
                return {"1000001y"}
            assert guest.poll() == 0
            guest.events.append("stopped-hfs-read")
            return set(layout.layout_fidelity.expected_names("100001").values())

        monkeypatch.setattr(layout.layout_fidelity, "folder_names", names)
    else:
        monkeypatch.setattr(runner.harness, "check_preconditions", lambda **kw: assets)
        monkeypatch.setattr(runner.scenario, "_await_boot_ready", lambda *a: True)
        monkeypatch.setattr(runner.scenario, "_await_ready", lambda *a: outcome != "no-ready")
        if runner is fractal:
            app_name = "Power Fractal" if outcome == "power-fractal" else "AltiVec Fractal Carbon"
            app = f"[APP] frontApp='{app_name}' modal=0 ticks=50\n"
            output = [app if outcome == "stale-app" else ""]
            open_count = 0

            def key(key_name):
                nonlocal open_count
                assert key_name == "super-o"
                open_count += 1
                if open_count == 2 and outcome not in ("failure", "stale-app", "cleanup-verdict"):
                    output.append(app)

            def log():
                markers = (OwnedGuest.log_text(guest)
                           if guest.poll() == 0 and outcome != "no-markers" else "")
                return "".join(output) + markers

            await_since = fractal.scenario._await_since
            ticks = iter((0.0, 0.0, 40.0))
            monkeypatch.setattr(fractal.drive, "time", SimpleNamespace(
                monotonic=lambda: next(ticks), sleep=lambda seconds: None))
            monkeypatch.setattr(fractal.scenario, "_await_since",
                                lambda *args: fail_or(None) or await_since(*args))
            def open_fractal_vnc(**kwargs):
                client = open_vnc(**kwargs)
                client.key = key
                return client

            def dispatch(ui, name, *, cursor, **kwargs):
                mark = cursor()
                ui.key("super-o")
                return mark

            monkeypatch.setattr(fractal.finder, "close_to_desktop", lambda ui: None)
            monkeypatch.setattr(fractal.finder, "open_volume", lambda ui, *a, **k: ui.key("super-o"))
            monkeypatch.setattr(fractal.finder, "dispatch_open", dispatch)
            monkeypatch.setattr(fractal, "Vnc", open_fractal_vnc)
            monkeypatch.setattr(guest, "log_text", log)
            owner_name = "Finder" if outcome == "stale-ui" else app_name
            owner_hex = owner_name.encode("mac_roman").hex()
            creator = b"????" if outcome == "wrong-creator" else b"ddPF"
            monkeypatch.setattr(fractal, "_dump", lambda *a: SimpleNamespace(
                raw={}, modal_active=False,
                foreground_process=Process((0, 3), owner_hex, b"APPL".hex(), creator.hex(),
                                           100, -1, 2, owner_hex)))
        else:
            volume = SimpleNamespace(title="Install CD", window_class="document", role="volume")
            snap = SimpleNamespace(windows=[volume], find=lambda **kw: [volume])
            monkeypatch.setattr(finder.uidump, "snapshot", lambda *a, **kw: snap)
            monkeypatch.setattr(finder, "_close_window", lambda *a: True)

            def open_item(client, path, title, **kwargs):
                if title == volume.title:
                    return fail_or(snap)
                if outcome in ("failure", "cleanup-verdict"):
                    return snap  # The expected negative check unexpectedly succeeded.
                raise TimeoutError("Install CD is on screen")

            monkeypatch.setattr(finder.uidump, "finder_open_and_wait", open_item)

    if outcome in ("exception", "cleanup-exception", "client-exception"):
        with pytest.raises(RuntimeError, match="guest journey went wrong"):
            runner.main()
    else:
        assert runner.main() == (0 if outcome == "success" else 1)

    assert guest.events[0] == "start"
    assert guest.events.count("terminate-attempt") == 1
    assert guest.events.count("vnc-close") == int(outcome != "no-ready")
    if outcome == "no-ready":
        assert "vnc-open" not in guest.events
    assert receipts
    if outcome in ("success", "shutdown-timeout", "no-markers", "cleanup-after-success"):
        assert guest.events.count("guest-shutdown") == 1
        assert guest.events.index("guest-shutdown") < guest.events.index("wait")
    else:
        assert "guest-shutdown" not in guest.events
        assert "wait" not in guest.events
    assert ("host-terminate" in guest.events) is (
        outcome not in ("success", "no-markers", "cleanup-after-success"))
    if outcome.startswith("cleanup-"):
        output = capsys.readouterr().out
        assert "secondary cleanup failure" in output
        if outcome == "cleanup-verdict":
            failure = {fractal: "did not become frontmost", finder: "nonexistent item did not raise",
                       layout: "Finder desktop not confirmed"}
            assert failure[runner] in output
    if runner is finder and (outcome.startswith("cleanup-") or outcome == "client-exception"):
        assert (tmp_path / "boot.log").read_text() == guest.log_text()
    if runner is layout:
        report = json.loads((tmp_path / "artifacts/guest-layout-fidelity.json").read_text())
        assert report["ok"] is (outcome == "success")
        assert report["bootLogReceipts"] == {"captured": True}
        assert report["run_nonce"] == "100001"
        assert report["active_kchr_verified"] is False
        assert report["preboot_nonce_overlap"] is False
        assert ("stopped-hfs-read" in guest.events) is (
            outcome in ("success", "cleanup-after-success"))
        if outcome in ("exception", "cleanup-exception", "client-exception"):
            assert report["failure_reason"] == "guest journey went wrong"
        if outcome.startswith("cleanup-"):
            assert report["cleanup_errors"]["process teardown"] == "secondary cleanup failure"
        if outcome == "client-exception":
            assert set(report["cleanup_errors"]) == {"native console teardown"}


BOOT = ("[SYSV] osVersion=0x0922\n[READY] desktop settled\n"
        "[VM-STATE] policy=hybrid source=NS_M18_GUEST_VM_OFF=1 default_here=guest-controlled "
        "(#1897, #3451)\n"
        "[VM-STATE] state=hybrid source=NS_M18_GUEST_VM_OFF=1\n"
        "[VM-STATE] decision=declined disk-asked-for-VM\n")
AF0_ERROR = "[UI-AUTH] AF0-LIVE t_ms=10 phase=2 from=ffff to=000a\n"
AF0_EXIT = ("[UI-AUTH] BEGIN synthetic\n"
            "[UI-AUTH] BYTES field=candidate_AF0 address=00000af0 length=2 status=1 domain=0 hex=ffff\n"
            "[UI-AUTH] END synthetic\n")


@pytest.mark.parametrize("outcome",
                         ["success", "ready", "modal", "af0", "alert", "assistant",
                          "invalid-pid", "exception"])
def test_installed_shutdown_requires_live_boot_health(monkeypatch, tmp_path, outcome):
    monkeypatch.setenv("NS_E2E_CONSOLE_TRANSPORT", "vnc")
    guest = OwnedGuest()
    source = tmp_path / "source.dsk"
    source.write_bytes(b"synthetic disk")
    work = tmp_path / "work"
    work.mkdir()
    evidence = tmp_path / "evidence"
    slot = tmp_path / "slot"
    rundir = slot / "runs" / "test"
    rundir.mkdir(parents=True)
    boot_log = rundir / "boot.log"
    app = "[APP] frontApp='Finder' modal=0 win=0x10 title='Desktop' ticks=50\n"
    if outcome == "alert":
        app += "[APP] frontApp='Finder' modal=1 win=0x11 title='Unexpected Alert' ticks=60\n"
    boot_log.write_text(BOOT + app + (AF0_ERROR if outcome == "af0" else ""))
    (rundir / "prefs").write_text("vncport 5999\n")
    lease_pid = 0 if outcome == "invalid-pid" else 424242
    (slot / "lease").write_text(f"rundir={rundir}\nemu_pid={lease_pid}\n")
    monkeypatch.setattr(installed.tempfile, "mkdtemp", lambda **kw: str(work))
    monkeypatch.setattr(installed, "clone_disk", lambda src, dst: dst.write_bytes(src.read_bytes()))
    monkeypatch.setattr(installed, "selected_profile", lambda path: "test-profile")
    monkeypatch.setattr(installed.subprocess, "Popen", lambda *a, **kw: guest)
    monkeypatch.setattr(installed.run_newworld, "OutputReader", lambda proc: SimpleNamespace(
        thread=SimpleNamespace(join=lambda **kw: None)))
    monkeypatch.setattr(installed.run_newworld, "wait_for_launch", lambda *a: boot_log)
    monkeypatch.setattr(installed, "Vnc", lambda **kw: GuestUI(guest))
    monkeypatch.setattr(installed.modal_alert, "detect_live", lambda *a, **kw: SimpleNamespace(
        awaiting_input=(outcome == "modal"), title="modal witness", text="modal text"))
    monkeypatch.setattr(installed.installer.uidump, "snapshot", lambda *a, **kw: SimpleNamespace(
        raw={}, windows=[SimpleNamespace(visible=True, role="desktop")]))

    def ready(*args, **kwargs):
        if outcome == "exception":
            raise RuntimeError("readiness probe failed")
        return "", None if outcome == "ready" else 0.1

    def assistant(*args, **kwargs):
        if outcome == "assistant":
            raise RuntimeError("assistant lost Finder custody")

    def send_signal(pid, sig):
        assert (pid, sig) == (424242, signal.SIGUSR1)
        guest.request_shutdown()

    def shutdown_wait(**kwargs):
        assert guest.events[-1] == "guest-shutdown"
        guest.wait(1.0)
        with boot_log.open("a") as log:
            log.write("[NM-QUEUE] identity=verified\n"
                      "[NM-QUEUE] request polls=2 records=0 alerts=0 seen=0\n"
                      "[BOOT] host shutdown requested\n" + AF0_EXIT)
        return SimpleNamespace(to_dict=lambda: {"outcome": "exited", "exitCode": 0})

    monkeypatch.setattr(installed.run_newworld, "wait_for_text", ready)
    monkeypatch.setattr(installed.installer, "quit_first_boot_assistant", assistant)
    monkeypatch.setattr(installed.os, "kill", send_signal)
    monkeypatch.setattr(installed.shutdown_wait, "wait_for_shutdown", shutdown_wait)
    argv = ["--system", str(source), "--artifacts", str(evidence), "--native-nvram", "off",
            "--settle", "0", "--guest-su-schedule", "as-installed"]
    if outcome == "exception":
        with pytest.raises(RuntimeError, match="readiness probe failed"):
            installed.main(argv)
    else:
        assert installed.main(argv) == {"success": 0, "assistant": 3, "invalid-pid": 3}.get(
            outcome, 1)
    record = json.loads((evidence / "installed-target-check.json").read_text())
    assert not work.exists()
    assert (evidence / "boot.log").is_file()
    if outcome == "success":
        assert record["shutdown"]["outcome"] == "exited"
        assert record["dserr"]["status"] == "clean"
        assert record["system_alert"]["status"] == "clear"
        assert guest.events == ["vnc-close", "guest-shutdown", "wait"]
    else:
        assert "shutdown" not in record
        assert "guest-shutdown" not in guest.events
        assert "host-terminate" in guest.events
        witness = {"ready": "readiness wait", "modal": "modal witness", "af0": "$AF0 error code",
                   "alert": "Unexpected Alert",
                   "assistant": "assistant lost Finder custody", "exception": "readiness probe failed"}
        if outcome == "invalid-pid":
            assert any("no lease-matched emulator PID" in reason for reason in record["reasons"])
        else:
            assert witness[outcome] in record["reasons"][0]


GESTALT_OFF = (
    "[FILE-MAPPING-GESTALT] generation=0 samples=2 "
    "flmp_err_raw=0000 flmp_oserr=0 flmp_attrs=00000003 "
    "api_present=1 multiple_files_fix=1 vm_err_raw=0000 vm_oserr=0 vm_attrs=00000001 "
    "vm_present=1 file_mapping_on=0 stable=1 integrity=PASS\n"
)


@pytest.mark.parametrize("mode,outcome", [
    ("observe", "success"), ("observe", "missing-terminal"), ("observe", "exception"),
    ("observe", "wrong-lease"), ("observe", "invalid-pid"), ("observe", "foreign-group"),
    ("observe", "stale-clone"), ("observe", "unpublished-lease"),
    ("treatment", "success"), ("treatment", "localization-failed"), ("treatment", "stale-clone"),
    ("restart", "success"), ("restart", "inactive"),
])
def test_packaged_vm_shutdown_follows_the_selected_journey(monkeypatch, tmp_path, mode, outcome):
    guest = OwnedGuest()
    pid = 424242
    guest.pid, guest.closed, bound = 123456, False, False
    work = tmp_path / "work"
    vm_home = work / "VMs/vm-1"
    vm_home.mkdir(parents=True)
    clone = vm_home / "clone.dsk"
    clone.write_bytes(b"private disk")
    clone_stat = clone.stat()
    boot_log = tmp_path / "boot.log"
    boot_log.write_text(BOOT + ("" if outcome in ("missing-terminal", "wrong-lease", "invalid-pid")
                                else GESTALT_OFF))
    source = tmp_path / "source.dsk"
    source.write_bytes(b"synthetic disk")
    profile = {"id": "vm-1"}
    real_custody = None

    def launch(*args, launcher):
        nonlocal real_custody
        if outcome != "unpublished-lease":
            return guest
        from test_nvram_launch_custody import fixture_command
        real_custody = launcher(fixture_command(tmp_path, parent_exits=True))
        return real_custody

    def close():
        guest.terminate()
        guest.closed = True

    def bind():
        nonlocal bound
        bound = True

    guest.close, guest.bound = close, bind
    adapter = SimpleNamespace(
        create=lambda path: {"profile": profile},
        set_graphics_adapter=lambda *a: {"profile": profile},
        set_sheepssl=lambda *a: {"profile": profile},
        disconnect_shared_folder=lambda *a: None, launch=launch)
    monkeypatch.setattr(vm.siliconsheep, "PackagedAcceptance", lambda *a, **k: adapter)
    monkeypatch.setattr(vm.imported, "create_request", lambda *a: None)
    monkeypatch.setattr(vm, "validate_managed_clone", lambda *a: {
        "systemDisk": str(clone), "vmHome": str(vm_home.resolve()),
        "nvram": str(vm_home.resolve() / vm.NVRAM_NAME), "diskDevice": clone_stat.st_dev,
        "diskInode": clone_stat.st_ino,
    })
    monkeypatch.setattr(vm, "boot_volume_name", lambda path: "Macintosh HD")
    monkeypatch.setattr(vm, "require_no_optical_prefs", lambda *a: None)
    monkeypatch.setattr(vm, "require_extfs_disabled", lambda *a: None)
    monkeypatch.setattr(vm.optical, "isolate_vnc_port", lambda home: 5999)
    monkeypatch.setattr(vm.optical, "vnc_port", lambda home: 5999)
    monkeypatch.setattr(vm.run_newworld, "wait_for_socket", lambda *a: True)
    monkeypatch.setattr(vm.run_newworld, "OutputReader", lambda proc: SimpleNamespace(
        text=lambda: '{"event":"vm-samepid-restarted","id":"vm-1"}\n'))
    def published_log(home, proc, **kw):
        if outcome == "unpublished-lease":
            from test_nvram_launch_custody import eventually, running
            token = tmp_path / "helper.pid"
            eventually(token.exists)
            assert running(int(token.read_text()))
            assert proc.wait(timeout=5) == 0  # Rust-parent analogue has already exited.
            return None
        return boot_log

    monkeypatch.setattr(vm.installer, "wait_for_packaged_boot_log", published_log)
    monkeypatch.setattr(vm.run_newworld, "wait_for_text",
                        lambda *a, **k: (boot_log.read_text(), 0.1))
    monkeypatch.setenv("NS_E2E_CONSOLE_TRANSPORT", "vnc")
    monkeypatch.setattr(vm, "Vnc", lambda **kw: GuestUI(guest))

    def replace_clone():
        if outcome == "stale-clone":
            clone.rename(vm_home / "old-clone.dsk")
            clone.symlink_to(vm_home / "old-clone.dsk")

    def observe_panel(*args):
        if outcome == "exception":
            raise RuntimeError("guest panel read raised")
        replace_clone()
        # Documented optional capture in the plain Gestalt arm.
        return {"status": "unreachable", "reason": "synthetic optional panel"}

    def localize(*args, **kwargs):
        replace_clone()
        if outcome == "localization-failed":
            return {"status": "INCONCLUSIVE", "actionFailureReason": "panel did not open"}
        return {"status": "PASS"}

    def request_shutdown(client, ui, proc, log, home, *, verify_owner):
        assert proc is guest and log == boot_log and home == vm_home
        assert verify_owner() == pid
        proc.request_shutdown()
        proc.wait(1.0)
        with log.open("a") as stream:
            stream.write(vm.POWERDOWN + "\n")

    def matching_lease(home):
        assert outcome != "unpublished-lease"
        assert home == vm_home
        rundir = tmp_path / "unrelated" if bound and outcome == "wrong-lease" else boot_log.parent
        return (0 if bound and outcome == "invalid-pid" else pid), rundir

    def signal_owner(owned_pid, sig):
        assert outcome not in ("wrong-lease", "invalid-pid", "foreign-group", "unpublished-lease")
        assert (owned_pid, sig) == (pid, signal.SIGTERM)
        guest.terminate()

    monkeypatch.setattr(vm, "observe_memory_panel", observe_panel)
    monkeypatch.setattr(vm, "localize_panel_spin", localize)
    monkeypatch.setattr(vm, "finder_shutdown", request_shutdown)
    monkeypatch.setattr(vm.installer, "managed_emulator_lease", matching_lease)
    monkeypatch.setattr(vm.os, "kill", signal_owner)
    monkeypatch.setattr(vm.os, "getpgid",
                        lambda pid: guest.pid + int(bound and outcome == "foreign-group"))
    argv = ["--source", str(source), "--work", str(work)]
    if mode == "treatment":
        argv += ["--localize-panel-spin", mode]
    if mode == "restart":
        argv += ["--qualify-pending-on-restart"]
        second = GESTALT_OFF.replace("generation=0", "generation=1")
        if outcome == "success":
            second = second.replace("vm_attrs=00000001", "vm_attrs=00000009").replace(
                "file_mapping_on=0", "file_mapping_on=1")

        def append_restart(*args, **kwargs):
            with boot_log.open("a") as stream:
                stream.write("[CUDA] authentic guest RESET acknowledged\n"
                             "[RESTART] machine reset/rebind complete\n" + BOOT + second)

        monkeypatch.setattr(vm.run_newworld_restart, "_finder_restart", append_restart)
        monkeypatch.setattr(vm.installer, "await_restart", lambda *a: None)
        monkeypatch.setattr(vm.installer, "wait_for_new_packaged_boot_log",
                            lambda *a, **k: boot_log)
        monkeypatch.setattr(vm, "await_actionable_finder", lambda *a, **k: None)
        monkeypatch.setattr(vm, "recover_finder_desktop", lambda *a, **k: None)
        monkeypatch.setattr(vm, "open_memory_from_finder", lambda *a, **k: None)
        monkeypatch.setattr(vm, "close_memory_to_finder", lambda *a, **k: None)
        monkeypatch.setattr(vm, "require_pending_on_receipt", lambda *a: {"requestedOn": True})
        monkeypatch.setattr(vm, "memory_on_off_state", lambda *a: {"requestedOn": True})

    if outcome == "unpublished-lease":
        from test_nvram_launch_custody import running
        with pytest.raises(vm.siliconsheep.AcceptanceError, match="did not publish a boot log"):
            vm.main(argv)
        record = json.loads((work / "artifacts/virtual-memory-observation.json").read_text())
        assert record["launchGroupSettled"] is True
        assert "diagnosticStop" not in record
        assert real_custody.closed
        assert not running(int((tmp_path / "helper.pid").read_text()))
        return
    if outcome == "exception":
        with pytest.raises(RuntimeError, match="guest panel read raised"):
            vm.main(argv)
    elif outcome == "foreign-group":
        with pytest.raises(vm.ShutdownOwnershipLost, match="outside the owned launch group"):
            vm.main(argv)
    else:
        assert vm.main(argv) == (0 if outcome == "success" else 4)
    record = json.loads((work / "artifacts/virtual-memory-observation.json").read_text())
    assert record["launchGroupSettled"] is True
    assert "bootLogReceipts" in record
    assert guest.events.count("guest-shutdown") == (1 if outcome == "success" else 0)
    assert guest.events.count("host-terminate") == (0 if outcome == "success" else 1)
    if outcome == "success":
        assert record["lifecycle"]["authenticPowerDown"] is True
    else:
        assert record["diagnosticStop"]["authenticGuestShutdown"] is False
        if outcome in ("wrong-lease", "invalid-pid", "foreign-group"):
            assert "emulatorPid" not in record["diagnosticStop"]
            detail = {"wrong-lease": "different boot log", "invalid-pid": "signalable PID",
                      "foreign-group": "outside the owned launch group"}[outcome]
            assert detail in record["diagnosticStop"]["leaseStopError"]
        else:
            assert record["diagnosticStop"]["emulatorPid"] == pid
    if outcome == "exception":
        assert record["error"] == "guest panel read raised"
    if outcome == "localization-failed":
        assert record["panelSpinLocalization"]["actionFailureReason"] == "panel did not open"
    if outcome == "inactive":
        assert record["restartQualification"]["reason"].endswith("capability-inactive")
    if outcome == "stale-clone":
        assert record["preShutdownIdentityUnchanged"] is False


def test_packaged_menu_ownership_refusal_blocks_retry_and_power_key(monkeypatch, tmp_path):
    log = tmp_path / "boot.log"
    log.write_text("")
    gestures = []
    checks = iter((12345, None))

    def verify():
        pid = next(checks)
        if pid is None:
            raise vm.ShutdownOwnershipLost("clone changed before retry")
        return pid

    def select(client, **kwargs):
        client.menu_select(230, 270, 140)
        client.menu_select(230, 270, 140)

    monkeypatch.setattr(vm.uidump, "snapshot", lambda *a, **k: None)
    monkeypatch.setattr(vm, "finder_shutdown_item",
                        lambda snap: SimpleNamespace(enabled=True, index=8))
    monkeypatch.setattr(vm, "_finder_shutdown_select", select)
    monkeypatch.setattr(vm.installer, "stop_authentically",
                        lambda *a, **k: pytest.fail("ownership refusal licensed a Power key"))
    client = SimpleNamespace(menu_select=lambda *position: gestures.append(position))
    with pytest.raises(vm.ShutdownOwnershipLost, match="clone changed before retry"):
        vm.finder_shutdown(client, tmp_path, OwnedGuest(), log, tmp_path, verify_owner=verify)
    assert gestures == [(230, 270, 140)]


@pytest.mark.parametrize("outcome", ["success", "panel-failed", "boot-failed", "exception"])
def test_coherent_vm_leg_only_shuts_down_after_panel_and_boot_witnesses(
        monkeypatch, tmp_path, outcome):
    from test_newworld_virtual_memory import _stub_lifecycle

    text = ("boot\n[CUDA] authentic guest RESET acknowledged\n"
            "restarted\n[CUDA] authentic guest RESET acknowledged\nre-enabled\n")
    args, _ = _stub_lifecycle(monkeypatch, tmp_path, [text])
    args.skip_persistence_relaunch = True
    shutdowns = []
    teardown = []
    monkeypatch.setattr(vm, "_coherent_stop_own", lambda proc, log: teardown.append(log))

    def panel(*args, **kwargs):
        if outcome == "exception":
            raise RuntimeError("final Memory observation failed")
        return None, {"requestedOn": outcome != "panel-failed"}

    def qualify(text, *, expect_vm_active, **kwargs):
        ok = outcome != "boot-failed" or kwargs["expected_generation"] != 2
        return {"status": "PASS" if ok else "FAIL", "expectVmActive": expect_vm_active,
                "failures": [] if ok else ["third generation lacked its VM witness"]}

    def shutdown(client, ui, proc, reader, log, **kwargs):
        shutdowns.append(log)
        return {"exitCode": 0}

    monkeypatch.setattr(vm, "_await_memory_controls", panel)
    monkeypatch.setattr(vm, "qualify_coherent_vmon_boot", qualify)
    monkeypatch.setattr(vm, "_coherent_shutdown", shutdown)
    assert vm.run_coherent_vmon_lifecycle(args, {}, vm.native_nvram.LaunchInputs("off")) == (
        0 if outcome == "success" else 1)
    log = tmp_path / "leg1/boot.log"
    assert shutdowns == ([log] if outcome == "success" else [])
    assert teardown == ([] if outcome == "success" else [log])
    record = json.loads((args.work / "artifacts/coherent-vmon-lifecycle.json").read_text())
    if outcome != "success":
        assert "shutdownLeg3" not in record
        expected = {"panel-failed": "did not confirm Virtual Memory On",
                    "boot-failed": "third generation lacked its VM witness",
                    "exception": "final Memory observation failed"}
        assert expected[outcome] in record["error"]
