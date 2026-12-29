"""Offline tests for #2799: app-backend NVRAM lane arms NS_NM_TRACE and judges system alerts.

Uses recorded 9.2.2 [NM-TRACE] fixtures from tests/fixtures/; no guest or live app is launched.
"""
from __future__ import annotations

from contextlib import nullcontext
import json
from pathlib import Path
from types import SimpleNamespace

import pytest

import run_hilite_persistence as hilite
import run_installed_target_check as health
import run_nvram as lane
from sse2e import nvram_app, nvram_reset_lane, system_alert

FIXTURES = Path(__file__).parent / "fixtures"
CLEAN_NM_LOG = (FIXTURES / "boot-922-native-off-nm-trace-excerpt.txt").read_text()
ALERT_NM_LOG = (FIXTURES / "boot-922-native-on-nm-trace-excerpt.txt").read_text()
IDENTITY = "0123456789abcdef0123456789abcdef"


def _health_boot_log(nm_excerpt: str) -> str:
    """Wrap an NM-TRACE excerpt with the health-judge markers a clean 9.2.2 boot emits."""
    return "\n".join([
        health.SYSV_922,
        health.VM_POLICY_HYBRID,
        health.VM_HYBRID,
        health.VM_DECLINED,
        "[NVRAM-NATIVE-WIRE] OWNER admitted generation=1 raw-hardware carrier",
        nm_excerpt.rstrip("\n"),
        "[UI-AUTH] BEGIN exit",
        "[UI-AUTH] RECORD ns=1000",
        "[UI-AUTH] BYTES field=candidate_AF0 address=00000af0 length=2 status=1 domain=0 hex=0000",
        "[UI-AUTH] END exit",
        hilite.POWERDOWN_ACK,
    ]) + "\n"


def _make_app_run(tmp_path: Path, *, env: list[str] | None = None,
                  adapter=None, observer=None, restart_mode: str | None = None, **kwargs):
    artifacts = tmp_path / "guest"
    artifacts.mkdir(parents=True, exist_ok=True)
    vm_id = "test-vm.sheepvm"
    library = tmp_path / "VMs"
    bundle = library / vm_id
    bundle.mkdir(parents=True, exist_ok=True)
    disk = bundle / "system.dsk"
    disk.write_bytes(b"fixture")
    actual_restart_mode = (restart_mode if restart_mode is not None
                           else getattr(adapter, "restart_mode", "same-pid"))
    default_env = "NS_NEWWORLD_RESTART=1" if actual_restart_mode == "same-pid" else "NS_NEWWORLD_RESTART=0"
    args = SimpleNamespace(
        system=disk,
        negative_control=False,
        persist_color="Green",
        restart_mode=actual_restart_mode,
        env=list(env or [default_env]),
        launch_timeout=30.0,
        shutdown_timeout=30.0,
        store_witness="[NVRAM-NATIVE-WIRE] OWNER admitted",
    )
    if adapter is None:
        adapter = SimpleNamespace(
            library=library,
            command=lambda *parts: ["silicon-sheep", "--acceptance", *parts],
            launch=lambda *_a, **_kw: SimpleNamespace(poll=lambda: 0, wait=lambda **_w: 0),
        )
    if observer is None:
        observer = SimpleNamespace(launch=lambda *a, **kw: None)
    profile = {"id": vm_id, "system_disk": str(disk), "native_nvram_device": IDENTITY}
    return nvram_app.AppRun(
        args, artifacts, disk, bundle, "newworld-native-product-v0228",
        observer=observer, adapter=adapter, profile=profile, **kwargs,
    )


def test_functional_app_launch_arms_nm_trace_overlay(tmp_path, monkeypatch):
    seen_overlays: list[dict[str, str]] = []

    class FakeProc:
        def poll(self):
            return 0

    def fake_launch(vm_id, overlays, *, launcher=None):
        seen_overlays.append(dict(overlays))
        return FakeProc()

    adapter = SimpleNamespace(
        library=tmp_path / "VMs",
        command=lambda *parts: ["silicon-sheep", "--acceptance", *parts],
        launch=fake_launch,
    )
    run = _make_app_run(
        tmp_path,
        env=["NS_NEWWORLD_RESTART=0", "NS_NVRAM_NATIVE_WIRE=1"],
        adapter=adapter,
    )
    monkeypatch.setattr(nvram_app.session, "OutputReader", lambda proc: SimpleNamespace())
    monkeypatch.setattr(run, "await_ready", lambda ordinal, **kw: None)

    run.launch("health")

    assert len(seen_overlays) == 1
    overlays = seen_overlays[0]
    assert overlays.get("NS_NM_TRACE") == "1"
    assert "NS_NVRAM_NATIVE_WIRE" not in overlays
    assert overlays["NS_UI_AUTH"] == "1"
    assert overlays["NS_INPUT_LOCKOUT"] == "1"
    assert overlays["NS_NVRAM_SERVICE_WITNESS"] == "1"
    assert run.result["launches"][0]["overlays"]["NS_NM_TRACE"] == "1"


def test_launch_overlays_respect_alert_modes_and_explicit_override(tmp_path):
    ui = tmp_path / "ui"
    enforce = nvram_app.launch_overlays(["NS_NEWWORLD_RESTART=0"], ui, alert_mode="enforce")
    report = nvram_app.launch_overlays(["NS_NEWWORLD_RESTART=0"], ui, alert_mode="report")
    off = nvram_app.launch_overlays(["NS_NEWWORLD_RESTART=0"], ui, alert_mode="off")
    override = nvram_app.launch_overlays(
        ["NS_NEWWORLD_RESTART=0", "NS_NM_TRACE=0"], ui, alert_mode="enforce",
    )

    assert enforce["NS_NM_TRACE"] == "1"
    assert report["NS_NM_TRACE"] == "1"
    assert "NS_NM_TRACE" not in off
    assert override["NS_NM_TRACE"] == "0"


def _run_stubbed_worker(tmp_path: Path, monkeypatch, *, stage: str, boot_log_text: str,
                        refusal_log_text: str | None = None):
    """Execute nvram_app.worker end-to-end with stubbed app/VNC/slot boundaries."""
    root = tmp_path / f"stage-{stage}"
    root.mkdir()
    system = tmp_path / "source.dsk"
    system.write_bytes(b"source-disk")
    app_bin = tmp_path / "silicon-sheep"
    app_bin.write_bytes(b"app")
    engine = tmp_path / "SheepShaver"
    engine.write_bytes(b"engine")

    recorded_launches: list[dict[str, str]] = []
    boot_counter = {"n": 0}

    class FakeAdapter:
        def __init__(self, binary, library, *, emulator):
            self.binary = Path(binary)
            self.library = Path(library)
            self.library.mkdir(parents=True, exist_ok=True)
            self.emulator = Path(emulator)
            self.vm_id = "mac-1.sheepvm"
            self.bundle = self.library / self.vm_id

        def command(self, *parts):
            return [str(self.binary), "--acceptance", *parts]

        def create(self, request_path, *, timeout=None):
            req = json.loads(Path(request_path).read_text())
            self.bundle.mkdir(parents=True, exist_ok=True)
            managed = self.bundle / "system.dsk"
            managed.write_bytes(b"managed-disk")
            (self.bundle / ".storage.lock").write_bytes(b"")
            state_dir = self.bundle / "nvram-state"
            state_dir.mkdir(exist_ok=True)
            (state_dir / "state.v1").write_bytes(b"state-bytes")
            profile = {
                "id": self.vm_id,
                "system_disk": str(managed),
                "native_nvram_device": None if req.get("nativeNvram") is False else IDENTITY,
            }
            return {"event": "created", "profile": profile}

        def profile(self, vm_id):
            return {"profile": {"id": vm_id, "native_nvram_device": IDENTITY}}

        def launch(self, vm_id, overlays, *, launcher=None):
            recorded_launches.append(dict(overlays))
            idx = boot_counter["n"]
            boot_counter["n"] += 1
            is_refusal = refusal_log_text is not None and "NS_UI_AUTH" not in overlays
            slot_dir = (
                root / "slot0" / "runs" / f"slot-run-{idx}"
                if is_refusal
                else root / f"slot-run-{idx}"
            )
            slot_dir.mkdir(parents=True, exist_ok=True)
            log_path = slot_dir / "boot.log"
            log_path.write_text(refusal_log_text if is_refusal else boot_log_text)
            if is_refusal:
                link = self.bundle / "last_run.log"
                if link.exists() or link.is_symlink():
                    link.unlink()
                link.symlink_to(log_path)
                lease = slot_dir.parents[1] / "lease"
                lease.write_text(f"env=HOME={self.bundle}\n")
                return SimpleNamespace(
                    pid=4242,
                    returncode=70,
                    communicate=lambda timeout=None: ("refused output\n", None),
                )
            return SimpleNamespace(
                pid=1000 + idx,
                _log_path=log_path,
                poll=lambda: 0,
                wait=lambda timeout=None: 0,
                terminate=lambda: None,
            )

    class FakeMonitor:
        def __init__(self, artifacts, binary):
            self.artifacts = Path(artifacts)
            self.artifacts.mkdir(parents=True, exist_ok=True)
            self.binary = Path(binary)
            self.errors: list[str] = []

        def __enter__(self):
            return self

        def __exit__(self, *_):
            return False

        def launch(self, *args, **kwargs):
            return None

    class FakeReader:
        def __init__(self, proc):
            self.thread = SimpleNamespace(join=lambda timeout=None: None)

        def text(self):
            return ""

    def fake_await_ready(self, ordinal, *, launch_timeout):
        self.boot_log = self.proc._log_path
        self.result["launches"][-1].setdefault("boot_logs", []).append(str(self.boot_log))

    def fake_read(self, step, **extra):
        self.snapshot_cache = SimpleNamespace(windows=[])
        rec = {
            "step": step,
            "hiliteRGB": lane.LAVENDER,
            "dserr": "0000",
            "native_service": {"status": "readable", "valueHex": "000f00a8"},
        }
        self.result["readings"].append(rec)
        return rec

    def fake_hilite_shutdown(self, ordinal):
        self.result.setdefault("shutdowns", []).append(
            {"ordinal": ordinal, "how": "finder-menu", "exit": 0, "powerdown": True}
        )

    monkeypatch.setattr(nvram_app.siliconsheep, "PackagedAcceptance", FakeAdapter)
    monkeypatch.setattr(nvram_app, "Monitor", FakeMonitor)
    monkeypatch.setattr(nvram_app.session, "OutputReader", FakeReader)
    monkeypatch.setattr(nvram_app.AppRun, "await_ready", fake_await_ready)
    monkeypatch.setattr(nvram_app.AppRun, "read", fake_read)
    monkeypatch.setattr(hilite.Run, "shutdown", fake_hilite_shutdown)
    monkeypatch.setattr(hilite.itc, "clone_disk", lambda src, dst: dst.write_bytes(src.read_bytes()))
    monkeypatch.setattr(hilite.itc, "selected_profile", lambda _d: "newworld-native-product-v0228")
    monkeypatch.setattr(hilite.vnc_driver, "shutdown", lambda: None)
    monkeypatch.setattr(lane.modal_alert, "classify",
                        lambda _snap: SimpleNamespace(awaiting_input=False, title="", text=""))
    monkeypatch.setattr(nvram_app.storage, "inspect", lambda _path, _id: {
        "selected_bank": 0, "partition_error": None, "hiliteRGB": lane.LAVENDER,
    })
    if refusal_log_text is not None:
        monkeypatch.setattr(nvram_app, "cold_inject", lambda *a, **kw: None)
        monkeypatch.setattr(nvram_app.session, "_host_processes", lambda: {})
        monkeypatch.setattr(
            nvram_app.session, "lifecycle_lease_identity",
            lambda lease, **kw: SimpleNamespace(
                run_dir=(root / "slot0" / "runs" / "slot-run-1").resolve(),
                to_dict=lambda: {"label": "siliconsheep"},
            ),
        )
        monkeypatch.setattr(nvram_app, "_launch_home",
                            lambda env_str: (root / "VMs/mac-1.sheepvm").resolve())

    args = SimpleNamespace(
        stage=stage,
        system=system,
        app=app_bin,
        engine=engine,
        artifacts=root,
    )
    rc = nvram_app.worker(args, lane)
    result = json.loads((root / "guest/hilite-persistence.json").read_text())
    return rc, result, recorded_launches, root


def test_clean_app_health_stage_scores_pass_with_recorded_alert_witness(tmp_path, monkeypatch):
    rc, result, launches, root = _run_stubbed_worker(
        tmp_path, monkeypatch, stage="health", boot_log_text=_health_boot_log(CLEAN_NM_LOG),
    )

    assert rc == 0
    assert launches[0]["NS_NM_TRACE"] == "1"
    assert result["verdict"] == "PASS"
    assert result["system_alert"]["status"] == "clear"
    assert result["system_alert"]["mode"] == "enforce"
    assert result["system_alert"]["reader"] == "trace"
    assert "22 install(s)" in result["system_alert"]["reason"]
    assert len(result["system_alerts"]) == 1
    assert result["system_alerts"][0]["ordinal"] == "health"
    assert (root / "storage-witness.json").exists()


def test_unexpected_nm_alert_fails_app_health_stage_under_enforce(tmp_path, monkeypatch):
    rc, result, launches, root = _run_stubbed_worker(
        tmp_path, monkeypatch, stage="health", boot_log_text=_health_boot_log(ALERT_NM_LOG),
    )

    assert rc == 1
    assert launches[0]["NS_NM_TRACE"] == "1"
    assert result["verdict"] == "FAIL"
    assert result["system_alert"]["status"] == "alert"
    assert result["system_alert"]["mode"] == "enforce"
    assert result["system_alert"]["reader"] == "trace"
    assert [a["rec"] for a in result["system_alert"]["alerts"]] == ["00b6c75c"]
    assert any("AppleTalk connection" in reason for reason in result["reasons"])
    assert not (root / "storage-witness.json").exists()


@pytest.mark.parametrize("mutator", [
    lambda text: "\n".join(line for line in text.splitlines() if "[NM-TRACE]" not in line) + "\n",
    lambda text: text.replace("summary installs=22", "summary installs=0"),
])
def test_missing_or_blind_nm_trace_is_unmeasured_not_pass(tmp_path, monkeypatch, mutator):
    boot_log = mutator(_health_boot_log(CLEAN_NM_LOG))
    rc, result, _, root = _run_stubbed_worker(
        tmp_path, monkeypatch, stage="health", boot_log_text=boot_log,
    )

    assert rc == 3
    assert result["verdict"] == "UNMEASURED"
    assert result["system_alert"]["status"] == "unmeasured"
    assert not (root / "storage-witness.json").exists()


def test_report_and_off_modes_do_not_change_verdict():
    alert = system_alert.scan_nm(ALERT_NM_LOG)
    result = {"system_alert": dict(alert.to_dict(), mode="report", reader="trace")}
    assert nvram_app.judge_system_alert(result, "PASS", [], alert_mode="report") == ("PASS", [])
    assert nvram_app.judge_system_alert(result, "PASS", [], alert_mode="off") == ("PASS", [])
    verdict, reasons = nvram_app.judge_system_alert(result, "PASS", [], alert_mode="enforce")
    assert verdict == "FAIL"
    assert any("AppleTalk connection" in r for r in reasons)
    # Missing witness under enforce must never silently pass.
    verdict_missing, reasons_missing = nvram_app.judge_system_alert(
        {}, "PASS", [], alert_mode="enforce",
    )
    assert verdict_missing == "UNMEASURED"
    assert any("no cleanly-exited boot log" in r for r in reasons_missing)
    # FAIL outranks UNMEASURED in both directions.
    unmeasured = {"system_alert": {"status": "unmeasured", "reason": "blind", "alerts": [], "source": "nm"}}
    assert nvram_app.judge_system_alert(unmeasured, "FAIL", ["guest fail"], alert_mode="enforce")[0] == "FAIL"
    assert nvram_app.judge_system_alert(result, "UNMEASURED", ["harness err"], alert_mode="enforce")[0] == "FAIL"


def test_hilite_persistence_stages_tolerate_appearance_modal_and_enforce_nm_alerts(tmp_path, monkeypatch):
    def _run_black_legs(*, boot_log: str, restart_log: str, relaunch_log: str):
        run = _make_app_run(tmp_path / f"case-{abs(hash((boot_log, restart_log, relaunch_log)))}")
        run.proc = SimpleNamespace(poll=lambda: None)
        run.result.update(
            colors=[
                {"spec": "Azul", "converged": True, "hiliteRGB": "9999ccccffff"},
                {"spec": "Black", "converged": True, "hiliteRGB": "000000000000"},
            ],
            restart={"verdict": "PERSISTED", "reason": "ok"},
            relaunch={"verdict": "PERSISTED", "reason": "ok"},
        )
        run.result["launches"].append({"ordinal": "boot"})
        boot_dir = tmp_path / f"boot-{abs(hash((boot_log, restart_log)))}"
        boot_dir.mkdir(exist_ok=True)
        old_log = boot_dir / "boot.log"
        gen1_text = hilite.SYSV_922 + "\n" + restart_log
        old_log.write_text(boot_log + hilite.CUDA_UNWIND + "\n" + gen1_text)
        run.boot_log = old_log
        monkeypatch.setattr(hilite.Run, "open_appearance", lambda self: (None, None))
        run.open_appearance()
        assert run._appearance_opened is True

        relaunch_path = boot_dir / "relaunch.log"
        relaunch_path.write_text(relaunch_log)

        monkeypatch.setattr(run, "special_y", lambda labels: 120)
        monkeypatch.setattr(nvram_app.hilite, "_finder_shutdown_select", lambda *a, **kw: None)
        monkeypatch.setattr(run, "await_ready", lambda ordinal, **kw: None)
        monkeypatch.setattr(
            hilite.Run, "shutdown",
            lambda self, ordinal: setattr(self, "proc", SimpleNamespace(poll=lambda: 0)),
        )

        run.restart()
        assert run._appearance_opened is False
        run.shutdown("restart")
        run.proc = SimpleNamespace(poll=lambda: None)
        run.boot_log = relaunch_path
        run._gen_offset = 0
        run.shutdown("relaunch")

        judge = nvram_app.app_result_judge(hilite.judge)
        return judge(run.result, negative_control=False), run.result

    picker_modal = "[APP] frontApp='Appearance' modal=1 win=0x1111 title='Color Picker' ticks=950\n"
    boot_with_picker = CLEAN_NM_LOG.replace(
        "[BOOT] host shutdown requested",
        picker_modal + hilite.RESET_ACK + "\n[BOOT] host shutdown requested",
    )

    (verdict, reasons), clean_res = _run_black_legs(
        boot_log=boot_with_picker, restart_log=CLEAN_NM_LOG, relaunch_log=CLEAN_NM_LOG,
    )
    assert (verdict, reasons) == ("PASS", [])
    assert [entry["ordinal"] for entry in clean_res["system_alerts"]] == [
        "boot", "restart", "relaunch",
    ]
    assert clean_res["system_alert"]["status"] == "clear"

    # Unexpected NM alert on the Appearance boot still FAILs (not UNMEASURED).
    alert_boot = ALERT_NM_LOG.replace(
        "[BOOT] host shutdown requested",
        picker_modal + hilite.RESET_ACK + "\n[BOOT] host shutdown requested",
    )
    (verdict_alert, reasons_alert), _ = _run_black_legs(
        boot_log=alert_boot, restart_log=CLEAN_NM_LOG, relaunch_log=CLEAN_NM_LOG,
    )
    assert verdict_alert == "FAIL"
    assert any("AppleTalk connection" in r for r in reasons_alert)

    # Unexpected Finder modal on the clean 'relaunch' leg also FAILs via scan_log.
    finder_modal = "[APP] frontApp='Finder' modal=1 win=0x2222 title='' ticks=999\n"
    modal_relaunch = CLEAN_NM_LOG.replace(
        "[BOOT] host shutdown requested",
        finder_modal + "[BOOT] host shutdown requested",
    )
    (verdict_modal, reasons_modal), _ = _run_black_legs(
        boot_log=boot_with_picker, restart_log=CLEAN_NM_LOG, relaunch_log=modal_relaunch,
    )
    assert verdict_modal == "FAIL"
    assert any("unexpected dialog" in r for r in reasons_modal)


def test_refusal_stage_keeps_app_refusal_unarmed_and_unscored(tmp_path, monkeypatch):
    refusal_log = "[NVRAM-NATIVE-WIRE] REFUSED both banks invalid\n"
    rc, result, launches, _ = _run_stubbed_worker(
        tmp_path,
        monkeypatch,
        stage="both-banks",
        boot_log_text=_health_boot_log(CLEAN_NM_LOG),
        refusal_log_text=refusal_log,
    )

    assert rc == 0
    assert result["verdict"] == "PASS"
    assert len(launches) == 2
    # Functional 'prime' boot arms NS_NM_TRACE; pre-guest refusal launch does not.
    assert launches[0]["NS_NM_TRACE"] == "1"
    assert launches[1] == {"NS_INPUT_LOCKOUT": "1"}
    assert "NS_NM_TRACE" not in launches[1]
    assert [entry["ordinal"] for entry in result["system_alerts"]] == ["prime"]
    assert result["system_alert"]["status"] == "clear"
    assert result["refusal"]["exit"] == 70


def test_crash_stage_skips_sigkilled_boot_and_scores_recovery_boot(tmp_path, monkeypatch):
    monkeypatch.setattr(hilite.Run, "shutdown", lambda self, ordinal: None)

    for label, recovery_log, expected_verdict in (
        ("clean", CLEAN_NM_LOG, "PASS"),
        ("alert", ALERT_NM_LOG, "FAIL"),
    ):
        run = _make_app_run(tmp_path / label)
        # Boot 1 was intentionally SIGKILLed: no shutdown() or restart(), no [NM-TRACE] summary.
        sigkilled = tmp_path / label / "sigkilled.log"
        sigkilled.write_text("[NM-TRACE] armed\n[READY] desktop settled\n")
        run.result["launches"].append({"ordinal": "boot", "boot_logs": [str(sigkilled)]})
        # Boot 2 ('crash-recovery') exits cleanly via shutdown().
        recovery = tmp_path / label / "recovery.log"
        recovery.write_text(recovery_log)
        run.boot_log = recovery
        run.shutdown("crash-recovery")
        run.result["stage_complete"] = True

        judge = nvram_app.app_result_judge(lane.stage_judge)
        verdict, _ = judge(run.result)
        assert verdict == expected_verdict
        assert [entry["ordinal"] for entry in run.result["system_alerts"]] == ["crash-recovery"]


def test_shutdown_records_alert_even_when_shutdown_raises_guest_failure(tmp_path, monkeypatch):
    run = _make_app_run(tmp_path)
    first_log = tmp_path / "boot1.log"
    first_log.write_text(CLEAN_NM_LOG)
    second_log = tmp_path / "boot2.log"
    second_log.write_text(ALERT_NM_LOG)

    monkeypatch.setattr(hilite.Run, "shutdown", lambda self, ordinal: None)
    run.boot_log = first_log
    run.shutdown("prime")
    assert run.result["system_alert"]["status"] == "clear"

    def failing_shutdown(self, ordinal):
        raise hilite.GuestFailure(f"{ordinal}: shutdown exit=1 powerdown=False")

    monkeypatch.setattr(hilite.Run, "shutdown", failing_shutdown)
    run.boot_log = second_log
    run.proc = SimpleNamespace(poll=lambda: 1)
    with pytest.raises(hilite.GuestFailure, match="shutdown exit=1"):
        run.shutdown("one-bank")

    assert [entry["ordinal"] for entry in run.result["system_alerts"]] == ["prime", "one-bank"]
    assert run.result["system_alert"]["status"] == "alert"
    assert [a["rec"] for a in run.result["system_alert"]["alerts"]] == ["00b6c75c"]


def test_invalid_alert_mode_and_unrecognized_status_fail_closed(tmp_path):
    with pytest.raises(ValueError, match="unknown system-alert mode"):
        nvram_app.launch_overlays(["NS_NEWWORLD_RESTART=0"], tmp_path / "ui", alert_mode="enforced")
    with pytest.raises(ValueError, match="unknown system-alert mode"):
        nvram_app.judge_system_alert({}, "PASS", [], alert_mode="bogus")
    with pytest.raises(ValueError, match="unknown system-alert mode"):
        nvram_app.app_result_judge(lane.stage_judge, alert_mode="bogus")
    with pytest.raises(ValueError, match="unknown system-alert mode"):
        _make_app_run(tmp_path, alert_mode="bogus")

    unknown = {"system_alert": {"status": "ok", "reason": "unexpected status", "alerts": [], "source": "nm"}}
    verdict, reasons = nvram_app.judge_system_alert(unknown, "PASS", [], alert_mode="enforce")
    assert verdict == "UNMEASURED"
    assert any("unrecognized status" in r for r in reasons)
    assert nvram_app.judge_system_alert(unknown, "FAIL", ["guest fail"], alert_mode="enforce")[0] == "FAIL"


def test_finder_special_shutdown_without_host_shutdown_marker(tmp_path, monkeypatch):
    # Finder Special > Shut Down exits cleanly without printing [BOOT] host shutdown requested.
    clean_finder_lines = [
        line for line in CLEAN_NM_LOG.splitlines()
        if system_alert.SHUTDOWN_MARKER not in line and "modal=1" not in line
    ]
    clean_finder_lines.insert(-1, hilite.POWERDOWN_ACK)
    clean_finder = "\n".join(clean_finder_lines) + "\n"
    assert system_alert.SHUTDOWN_MARKER not in clean_finder

    modal_line = "[APP] frontApp='Finder' modal=1 win=0x2222 title='' ticks=950"
    modal_finder = clean_finder.replace(
        hilite.POWERDOWN_ACK, f"{modal_line}\n{hilite.POWERDOWN_ACK}",
    )

    alert_finder_lines = [
        line for line in ALERT_NM_LOG.splitlines()
        if system_alert.SHUTDOWN_MARKER not in line and "modal=1" not in line
    ]
    alert_finder_lines.insert(-1, hilite.POWERDOWN_ACK)
    alert_finder = "\n".join(alert_finder_lines) + "\n"
    assert system_alert.SHUTDOWN_MARKER not in alert_finder

    assert nvram_app.score_boot_log(clean_finder).status == "clear"
    assert nvram_app.score_boot_log(modal_finder).status == "alert"
    assert nvram_app.score_boot_log(alert_finder).status == "alert"

    monkeypatch.setattr(hilite.Run, "shutdown", lambda self, ordinal: None)
    judge = nvram_app.app_result_judge(lane.stage_judge)
    for label, text, expected in (
        ("clean", clean_finder, "PASS"),
        ("modal", modal_finder, "FAIL"),
        ("nm-alert", alert_finder, "FAIL"),
    ):
        run = _make_app_run(tmp_path / label)
        log_path = tmp_path / label / "boot.log"
        log_path.write_text(text)
        run.boot_log = log_path
        run.shutdown("health")
        run.result["stage_complete"] = True
        verdict, _ = judge(run.result)
        assert verdict == expected


def test_reset_lane_wires_app_result_judge(tmp_path, monkeypatch):
    root = tmp_path / "reset-root"
    root.mkdir()
    system = tmp_path / "source.dsk"
    system.write_bytes(b"source-disk")
    app_bin = tmp_path / "silicon-sheep"
    app_bin.write_bytes(b"app")
    engine = tmp_path / "SheepShaver"
    engine.write_bytes(b"engine")

    class FakeAdapter:
        def __init__(self, binary, library, *, emulator):
            self.library = Path(library)
            self.library.mkdir(parents=True, exist_ok=True)
            self.bundle = self.library / "reset-mac.sheepvm"

        def create(self, request_path, *, timeout=None):
            self.bundle.mkdir(parents=True, exist_ok=True)
            managed = self.bundle / "system.dsk"
            managed.write_bytes(b"managed")
            return {
                "event": "created",
                "profile": {
                    "id": "reset-mac.sheepvm",
                    "system_disk": str(managed),
                    "native_nvram_device": IDENTITY,
                },
            }

    captured: dict[str, object] = {}

    def fake_hilite_main(argv, *, observer=None, driver=None, result_judge=None, run_factory=None):
        captured["result_judge"] = result_judge
        return 0

    monkeypatch.setattr(nvram_reset_lane, "PackagedAcceptance", FakeAdapter)
    monkeypatch.setattr(nvram_reset_lane, "Monitor",
                        lambda *a, **kw: nullcontext(SimpleNamespace(errors=[])))
    monkeypatch.setattr(nvram_reset_lane.hilite, "main", fake_hilite_main)

    args = SimpleNamespace(
        reset_arm="clean-preferences",
        artifacts=root,
        system=system,
        app=app_bin,
        engine=engine,
    )
    assert nvram_reset_lane.worker(args, lane) == 0

    judge = captured["result_judge"]
    assert callable(judge) and judge is not lane.stage_judge
    alert = system_alert.scan_nm(ALERT_NM_LOG)
    clear = system_alert.scan_nm(CLEAN_NM_LOG)
    assert judge({"stage_complete": True, "system_alert": clear.to_dict()}) == ("PASS", [])
    verdict, reasons = judge({"stage_complete": True, "system_alert": alert.to_dict()})
    assert verdict == "FAIL" and any("AppleTalk connection" in r for r in reasons)
    assert judge({"stage_complete": True})[0] == "UNMEASURED"


def test_app_restart_same_pid_gen_isolation(tmp_path, monkeypatch):
    run = _make_app_run(tmp_path, env=["NS_NEWWORLD_RESTART=1"])
    log_path = tmp_path / "boot.log"

    # Gen 0 has Appearance opened and then a modal alert, but NO [NM-TRACE] summary (atexit not reached)
    gen0_nm = "\n".join(l for l in CLEAN_NM_LOG.splitlines()
                        if "[NM-TRACE] summary" not in l and hilite.POWERDOWN_ACK not in l)
    gen0_text = "\n".join([
        health.SYSV_922,
        health.VM_POLICY_HYBRID,
        health.VM_HYBRID,
        health.VM_DECLINED,
        "[NVRAM-NATIVE-WIRE] OWNER admitted generation=1 raw-hardware carrier",
        gen0_nm,
        "[APP] title='Appearance' front=1 modal=1",
        "[CUDA] authentic guest RESET acknowledged",
        "[CUDA] authentic guest RESET acknowledged; unwinding CPU",
    ]) + "\n"

    # Gen 1 is clean without modal, and process exit prints [NM-TRACE] summary
    gen1_nm = "\n".join(l for l in CLEAN_NM_LOG.splitlines() if "[NM-TRACE] summary" not in l)
    gen1_text = "\n".join([
        health.SYSV_922,
        gen1_nm,
        "[CUDA] authentic guest POWERDOWN acknowledged",
        "[NM-TRACE] summary installs=22 alerts=0 removes=27 refused=0",
    ]) + "\n"
    log_path.write_text(gen0_text + gen1_text)

    run.boot_log = log_path
    run.args.restart_mode = "same-pid"
    run.args.launch_timeout = 10.0
    run.args.ready_timeout = 5.0
    run.args.settle = 0.0
    run.args.shutdown_timeout = 10.0
    run.proc = SimpleNamespace(poll=lambda: None, wait=lambda **_: 0)
    run.vnc = SimpleNamespace(close=lambda **_: None)
    run.reader = SimpleNamespace(thread=SimpleNamespace(join=lambda **_: None))
    run.result["launches"].append({"ordinal": "boot", "boot_logs": [str(log_path)]})
    run._appearance_opened = True

    monkeypatch.setattr(hilite.vmr, "_finder_shutdown_select", lambda *a, **kw: None)
    monkeypatch.setattr(run, "special_y", lambda *a: 100)

    run.restart()

    # Gen 0 was recorded with ordinal "boot" and scored clear (modal ignored due to Appearance)
    assert len(run.result["system_alerts"]) == 1
    assert run.result["system_alerts"][0]["ordinal"] == "boot"
    assert run.result["system_alerts"][0]["status"] == "clear"
    assert run.result["restart_proof"]["guest_reset"] is True
    assert run.result["restart_proof"]["in_process_unwind"] is True
    assert run.result["restart_proof"]["post_reset_ready"] is True
    assert run._appearance_opened is False

    # Simulate final shutdown
    run.proc.poll = lambda: 0
    run.shutdown("restart")

    # Gen 1 alert was recorded on shutdown and overall status is clear
    assert len(run.result["system_alerts"]) == 2
    assert run.result["system_alerts"][1]["ordinal"] == "restart"
    assert run.result["system_alerts"][1]["status"] == "clear"
    assert run.result["system_alert"]["status"] == "clear"


def test_app_restart_same_pid_negative_gen0_nm_alert(tmp_path, monkeypatch):
    run = _make_app_run(tmp_path, env=["NS_NEWWORLD_RESTART=1"])
    log_path = tmp_path / "boot.log"

    # Gen 0 has an unhandled NM-TRACE alert
    gen0_nm = "\n".join(l for l in ALERT_NM_LOG.splitlines()
                        if "[NM-TRACE] summary" not in l and hilite.POWERDOWN_ACK not in l)
    gen0_text = "\n".join([
        health.SYSV_922,
        gen0_nm,
        "[CUDA] authentic guest RESET acknowledged",
        "[CUDA] authentic guest RESET acknowledged; unwinding CPU",
    ]) + "\n"

    gen1_nm = "\n".join(l for l in CLEAN_NM_LOG.splitlines() if "[NM-TRACE] summary" not in l)
    gen1_text = "\n".join([
        health.SYSV_922,
        gen1_nm,
        "[CUDA] authentic guest POWERDOWN acknowledged",
        "[NM-TRACE] summary installs=22 alerts=1 removes=27 refused=0",
    ]) + "\n"
    log_path.write_text(gen0_text + gen1_text)

    run.boot_log = log_path
    run.args.restart_mode = "same-pid"
    run.args.launch_timeout = 10.0
    run.args.ready_timeout = 5.0
    run.args.settle = 0.0
    run.args.shutdown_timeout = 10.0
    run.proc = SimpleNamespace(poll=lambda: None, wait=lambda **_: 0)
    run.vnc = SimpleNamespace(close=lambda **_: None)
    run.reader = SimpleNamespace(thread=SimpleNamespace(join=lambda **_: None))
    run.result["launches"].append({"ordinal": "boot", "boot_logs": [str(log_path)]})

    monkeypatch.setattr(hilite.vmr, "_finder_shutdown_select", lambda *a, **kw: None)
    monkeypatch.setattr(run, "special_y", lambda *a: 100)

    run.restart()
    assert run.result["system_alerts"][0]["status"] == "alert"
    assert run.result["system_alert"]["status"] == "alert"

    run.proc.poll = lambda: 0
    run.shutdown("restart")
    assert run.result["system_alert"]["status"] == "alert"


def test_app_restart_same_pid_negative_gen1_modal_alert(tmp_path, monkeypatch):
    run = _make_app_run(tmp_path, env=["NS_NEWWORLD_RESTART=1"])
    log_path = tmp_path / "boot.log"

    gen0_nm = "\n".join(l for l in CLEAN_NM_LOG.splitlines()
                        if "[NM-TRACE] summary" not in l and hilite.POWERDOWN_ACK not in l)
    gen0_text = "\n".join([
        health.SYSV_922,
        gen0_nm,
        "[CUDA] authentic guest RESET acknowledged",
        "[CUDA] authentic guest RESET acknowledged; unwinding CPU",
    ]) + "\n"

    # Gen 1 has an unexpected modal dialog after READY and before shutdown request
    gen1_nm = "\n".join(l for l in CLEAN_NM_LOG.splitlines() if "[NM-TRACE] summary" not in l)
    modal_line = "[APP] frontApp='Finder' modal=1 win=0xdeadbeef title='Crash Alert' ticks=1200\n"
    gen1_nm = gen1_nm.replace(
        "[BOOT] host shutdown requested",
        modal_line + "[BOOT] host shutdown requested",
    )
    gen1_text = "\n".join([
        health.SYSV_922,
        gen1_nm,
        "[CUDA] authentic guest POWERDOWN acknowledged",
        "[NM-TRACE] summary installs=22 alerts=0 removes=27 refused=0",
    ]) + "\n"
    log_path.write_text(gen0_text + gen1_text)

    run.boot_log = log_path
    run.args.restart_mode = "same-pid"
    run.args.launch_timeout = 10.0
    run.args.ready_timeout = 5.0
    run.args.settle = 0.0
    run.args.shutdown_timeout = 10.0
    run.proc = SimpleNamespace(poll=lambda: None, wait=lambda **_: 0)
    run.vnc = SimpleNamespace(close=lambda **_: None)
    run.reader = SimpleNamespace(thread=SimpleNamespace(join=lambda **_: None))
    run.result["launches"].append({"ordinal": "boot", "boot_logs": [str(log_path)]})

    monkeypatch.setattr(hilite.vmr, "_finder_shutdown_select", lambda *a, **kw: None)
    monkeypatch.setattr(run, "special_y", lambda *a: 100)

    run.restart()
    assert run.result["system_alerts"][0]["status"] == "clear"

    run.proc.poll = lambda: 0
    run.shutdown("restart")
    assert run.result["system_alerts"][1]["status"] == "alert"
    assert run.result["system_alert"]["status"] == "alert"


def test_app_restart_same_pid_missing_unwind_fails(tmp_path, monkeypatch, virtual_time):
    clock = virtual_time(nvram_app)
    run = _make_app_run(tmp_path, env=["NS_NEWWORLD_RESTART=1"])
    log_path = tmp_path / "boot.log"
    log_path.write_text(
        _health_boot_log(CLEAN_NM_LOG) +
        "[CUDA] authentic guest RESET acknowledged\n"
    )
    run.boot_log = log_path
    run.args.restart_mode = "same-pid"
    run.proc = SimpleNamespace(poll=lambda: None)
    run.vnc = SimpleNamespace(close=lambda **_: None)

    monkeypatch.setattr(hilite.vmr, "_finder_shutdown_select", lambda *a, **kw: None)
    monkeypatch.setattr(run, "special_y", lambda *a: 100)

    with pytest.raises(hilite.GuestFailure, match="did not observe"):
        run.restart()
    assert 30 <= clock.now < 30.2


def test_app_run_open_console_uses_unique_rpc_socket_without_vncport(tmp_path, monkeypatch):
    run = _make_app_run(tmp_path)
    run.proc = SimpleNamespace(poll=lambda: None)
    log_path = tmp_path / "boot.log"
    sock = tmp_path / "rpc.sock"
    log_path.write_text(f"[RPC] C2.0 server listening at {sock}\n")

    seen: list[tuple[Path, float, bool]] = []

    def fake_connect(path, timeout=20.0):
        return SimpleNamespace(path=path, timeout=timeout)

    def fake_rpc_console(client, *, owns_rpc=True):
        seen.append((client.path, client.timeout, owns_rpc))
        return SimpleNamespace(client=client, owns_rpc=owns_rpc)

    monkeypatch.setattr(nvram_app.rpc.RpcClient, "connect", staticmethod(fake_connect))
    monkeypatch.setattr(nvram_app, "RpcConsole", fake_rpc_console)
    console = run._open_console(log_path)
    assert console.owns_rpc is True
    assert seen == [(sock, 20.0, True)]


def test_app_run_open_console_refuses_missing_or_duplicate_rpc_listener(tmp_path):
    run = _make_app_run(tmp_path)
    run.proc = SimpleNamespace(poll=lambda: 0)

    missing_log = tmp_path / "missing.log"
    missing_log.write_text("[READY] desktop settled\n")
    with pytest.raises(hilite.HarnessRefusal, match="no unique RPC listener"):
        run._open_console(missing_log)

    run.proc = SimpleNamespace(poll=lambda: None)
    dup_log = tmp_path / "dup.log"
    dup_log.write_text(
        "[RPC] C2.0 server listening at /tmp/a.sock\n"
        "[RPC] C2.0 server listening at /tmp/b.sock\n"
    )
    with pytest.raises(hilite.HarnessRefusal, match="at most 1 RPC listener"):
        run._open_console(dup_log)


def test_app_and_reset_workers_authorize_console_owner_pid_without_vnc_isolation(tmp_path, monkeypatch):
    for worker_mod in (nvram_app, nvram_reset_lane):
        root = tmp_path / worker_mod.__name__
        root.mkdir()
        system_disk = tmp_path / f"{worker_mod.__name__}.dsk"
        system_disk.write_bytes(b"disk")
        created_adapters = []
        created_monitors = []

        class FakeAdapter:
            def __init__(self, app, library, emulator=None):
                self.app = app
                self.library = library
                self.emulator = emulator
                self.console_owner_pid = None
                self._bundle = library / "vm-1.sheepvm"
                self._bundle.mkdir(parents=True, exist_ok=True)
                (self._bundle / "system.dsk").write_bytes(b"cloned")
                created_adapters.append(self)

            def create(self, request, timeout=900):
                return {
                    "profile": {
                        "id": "vm-1.sheepvm",
                        "system_disk": str(self._bundle / "system.dsk"),
                        "native_nvram_device": IDENTITY,
                    }
                }

        class FakeMonitor:
            def __init__(self, artifacts, binary):
                self.errors = []
                created_monitors.append(self)

            def __enter__(self):
                return self

            def __exit__(self, *_):
                return False

        import sse2e.siliconsheep as ss_mod
        monkeypatch.setattr(ss_mod, "PackagedAcceptance", FakeAdapter)
        if hasattr(worker_mod, "PackagedAcceptance"):
            monkeypatch.setattr(worker_mod, "PackagedAcceptance", FakeAdapter)
        monkeypatch.setattr(worker_mod, "Monitor", FakeMonitor)
        monkeypatch.setattr(hilite.vmr, "main", lambda *a, **kw: 42)
        monkeypatch.setattr(nvram_app.hilite, "main", lambda *a, **kw: 42)
        monkeypatch.setattr(nvram_reset_lane.hilite, "main", lambda *a, **kw: 42)
        import sse2e.ports as ports_mod
        monkeypatch.setattr(
            ports_mod, "isolate_vnc_port",
            lambda *_a, **_kw: (_ for _ in ()).throw(AssertionError("should not isolate VNC port")),
        )

        args = SimpleNamespace(
            stage="health" if worker_mod is nvram_app else "reset",
            reset_arm="clean-preferences",
            system=system_disk,
            app=tmp_path / "SheepStation",
            engine=tmp_path / "SheepShaver",
            artifacts=root,
        )
        rc = worker_mod.worker(args, lane)
        assert rc == 42
        assert len(created_adapters) == 1
        assert created_adapters[0].console_owner_pid == nvram_app.os.getpid()


def test_app_run_stop_own_launch_waits_for_wrapper_before_terminating_app(tmp_path, monkeypatch):
    run = _make_app_run(tmp_path)
    rundir = tmp_path / "slot1" / "runs" / "r1"
    rundir.mkdir(parents=True)
    (rundir / "boot.log").write_text("")
    lease = tmp_path / "slot1" / "lease"
    lease.write_text(f"rundir={rundir}\nwrapper_pid=4242\n")
    events: list[tuple[object, object]] = []
    probes = 0

    def fake_kill(pid, sig):
        nonlocal probes
        events.append(("kill", (pid, sig)))
        if sig == 0:
            probes += 1
            if probes >= 2:
                raise ProcessLookupError

    class Proc:
        def poll(self):
            return None

        def terminate(self):
            events.append(("proc", "terminate"))

        def wait(self, timeout=None):
            return 0

    run.boot_log = rundir / "boot.log"
    run.proc = Proc()
    monkeypatch.setattr(nvram_app.os, "kill", fake_kill)
    monkeypatch.setattr(nvram_app.time, "sleep", lambda _s: None)
    run.stop_own_launch()
    assert events == [
        ("kill", (4242, nvram_app.signal.SIGTERM)),
        ("kill", (4242, 0)),
        ("kill", (4242, 0)),
        ("proc", "terminate"),
    ]


def test_app_run_restart_accepts_pmu_markers_and_rejects_missing_unwind(
    tmp_path, monkeypatch, virtual_time,
):
    pmu_ack = nvram_app.session.PMU_RESET_ACK_MARKER
    pmu_unwind = nvram_app.session.PMU_UNWIND_MARKER

    run = _make_app_run(tmp_path / "pmu-ok")
    run.proc = SimpleNamespace(poll=lambda: None)
    run.result["launches"].append({"ordinal": "boot"})
    boot_dir = tmp_path / "pmu-boot"
    boot_dir.mkdir()
    old_log = boot_dir / "boot.log"
    gen1_text = f"{hilite.READY}\n{hilite.SYSV_922}\n{CLEAN_NM_LOG}"
    old_log.write_text(f"{CLEAN_NM_LOG}{pmu_unwind}\n{gen1_text}")
    run.boot_log = old_log
    monkeypatch.setattr(run, "special_y", lambda labels: 124)
    monkeypatch.setattr(nvram_app.hilite, "_finder_shutdown_select", lambda *a, **kw: None)
    monkeypatch.setattr(run, "await_ready", lambda ordinal, **kw: None)

    run.restart()
    assert all(run.result["restart_proof"].values())

    gen0_only_ack = f"{pmu_ack}\n"
    assert not nvram_app.app_same_pid_restart_proof(
        gen0_only_ack + gen1_text, 0, len(gen0_only_ack), old_log, old_log, True,
    )["in_process_unwind"]

    clock = virtual_time(nvram_app)
    bad_run = _make_app_run(tmp_path / "pmu-missing-unwind")
    bad_run.proc = SimpleNamespace(poll=lambda: None)
    bad_log = boot_dir / "bad.log"
    bad_log.write_text(f"{pmu_ack}\n")
    bad_run.boot_log = bad_log
    monkeypatch.setattr(bad_run, "special_y", lambda labels: 124)
    monkeypatch.setattr(nvram_app.hilite, "_finder_shutdown_select", lambda *a, **kw: None)
    with pytest.raises(nvram_app.hilite.GuestFailure, match="did not observe"):
        bad_run.restart()
    assert 30 <= clock.now < 30.2


def test_app_run_special_select_kwargs_uses_lower_edge_review_and_falls_back(tmp_path, monkeypatch):
    from sse2e import uidump

    run = _make_app_run(tmp_path / "special-kw")
    run.vnc = SimpleNamespace(held_menu_review_select=lambda *_a, **_kw: None)
    run.snapshot_cache = uidump.Snapshot({
        "sysVersion": "9.2.2",
        "frontWindowIndex": -1,
        "screen": {"width": 640, "height": 480, "depth": 32},
        "windows": [],
        "menuBar": {
            "height": 20,
            "menus": [{
                "title": "Special",
                "menuLeft": 218,
                "menuTitleRight": 277,
                "enabled": True,
                "items": [
                    {"index": 7, "text": "Sleep", "enabled": True},
                    {"index": 8, "text": "Restart", "enabled": True},
                    {"index": 9, "text": "Shut Down ", "enabled": True},
                ],
            }],
        },
    })

    seen: list[tuple[object, ...]] = []

    def fake_select_menu(
        driver, menu_name, item_name, *, vnc, snapshot, allow_shortcut, settle, review,
    ):
        menu = snapshot.menu_bar.menu(menu_name)
        item = menu.items[1]
        bounds = review("dummy.png", menu, item)
        seen.append((menu_name, item_name, allow_shortcut, settle, bounds))

    monkeypatch.setattr(nvram_app.menus, "select_menu", fake_select_menu)
    monkeypatch.setattr(
        nvram_app.menus, "locate_menu_item_bounds",
        lambda path, menu, item, bar_height=20, guest_size=None: (220, 133, 300, 148),
    )

    kw = run._special_select_kwargs("Restart")
    assert kw["menu_x"] == 247
    assert kw["visual_select"]() == "done"
    assert seen == [("Special", "Restart", False, 2.5, (220, 147, 300, 149))]

    def failing_band_mismatch(*_a, **_kw):
        raise nvram_app.menus.MenuReviewError("could not align visual rows (8 band(s)) with 9 item(s)")

    monkeypatch.setattr(nvram_app.menus, "select_menu", failing_band_mismatch)
    assert run._special_select_kwargs("Restart")["visual_select"]() == "fallback"

    def failing_transient(*_a, **_kw):
        raise nvram_app.menus.MenuReviewError("open menu frame for 'Special' not found")

    monkeypatch.setattr(nvram_app.menus, "select_menu", failing_transient)
    assert run._special_select_kwargs("Restart")["visual_select"]() == "retry"

    def cleanup_error(*_a, **_kw):
        raise nvram_app.hilite.vnc_driver.HeldMenuCleanupError("button stranded")

    monkeypatch.setattr(nvram_app.menus, "select_menu", cleanup_error)
    with pytest.raises(nvram_app.hilite.vnc_driver.HeldMenuCleanupError, match="button stranded"):
        run._special_select_kwargs("Restart")["visual_select"]()
