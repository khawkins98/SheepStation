from __future__ import annotations

import re
from pathlib import Path

import run_golden_path
import run_webview_variation


REPO = Path(__file__).resolve().parents[3]


def webdriver_test_phases() -> set[str]:
    sources = [
        REPO / "SheepStation/test/webview/specs/smoke.spec.ts",
        REPO / "SheepStation/test/webview/specs/tour.spec.ts",
    ]
    phases: set[str] = set()
    for source in sources:
        text = source.read_text()
        # Walk backwards from the selector ternary to its balanced parenthesized condition. This
        # survives formatter line-wraps while remaining bounded to the selector, so strings in a
        # test body cannot be mistaken for phases and a reflow cannot hide a new runnerless phase.
        for marker in re.finditer(r"\?\s*it\s*:\s*it\.skip", text):
            cursor = marker.start() - 1
            depth = 0
            while cursor >= 0:
                if text[cursor] == ")":
                    depth += 1
                elif text[cursor] == "(":
                    if depth == 0:
                        break
                    depth -= 1
                cursor -= 1
            assert cursor >= 0, "phase selector must be parenthesized"
            condition = text[cursor:marker.start()]
            phases.update(re.findall(r'["\']([a-z][a-z0-9-]+)["\']', condition))
        phases.update(re.findall(r'^const TOUR_PHASE = ["\']([^"\']+)["\'];$', text, re.MULTILINE))
    return phases


def test_every_webdriver_phase_has_one_named_owner_or_explicit_superset() -> None:
    """A new conditional test cannot quietly become another hand-only phase."""
    golden = {stage.phase for stage in run_golden_path.STAGES if stage.kind == "webview"}
    variations = set(run_webview_variation.VARIATIONS)
    superseded = set(run_webview_variation.SUPERSEDED_PHASES)
    smoke = {"tour"}
    owners = golden | variations | superseded | smoke

    assert webdriver_test_phases() == owners
    assert not (golden & variations)
    assert not ((golden | variations) & superseded)
    assert set(run_webview_variation.PHASE_EVIDENCE) == variations
    for alias, owner in run_webview_variation.SUPERSEDED_PHASES.items():
        assert owner in golden
        assert alias not in variations


def test_shutdown_stall_phase_refuses_a_schedule_off_source(capsys) -> None:
    """#3013: a cleared Software Update schedule cannot show the stall the phase certifies."""
    import pytest

    with pytest.raises(SystemExit):
        run_webview_variation.main(["--phase", "shutdown-stall"])
    assert "requires --guest-su-schedule as-installed" in capsys.readouterr().err


def test_shutdown_stall_refuses_missing_or_invalid_env_upfront(monkeypatch, capsys) -> None:
    """Missing/malformed NS_SHUTDOWN_STALL_EXPECT or NS_RTC_EPOCH must exit 4 UNMEASURED upfront."""
    import pytest

    monkeypatch.setattr(
        run_webview_variation,
        "su_import_source",
        lambda *_a, **_kw: pytest.fail("must refuse before importing source"),
    )
    for env_patch in (
        {},
        {"NS_SHUTDOWN_STALL_EXPECT": "healthy"},
        {"NS_RTC_EPOCH": "3879103029"},
        {"NS_SHUTDOWN_STALL_EXPECT": "bogus", "NS_RTC_EPOCH": "3879103029"},
        {"NS_SHUTDOWN_STALL_EXPECT": "stall", "NS_RTC_EPOCH": "not-an-int"},
        {"NS_SHUTDOWN_STALL_EXPECT": "stall", "NS_RTC_EPOCH": "03877531200"},
        {"NS_SHUTDOWN_STALL_EXPECT": "healthy", "NS_RTC_EPOCH": "4294967296"},
        {"NS_SHUTDOWN_STALL_EXPECT": "healthy", "NS_RTC_EPOCH": "0xE7334895"},
    ):
        monkeypatch.delenv("NS_SHUTDOWN_STALL_EXPECT", raising=False)
        monkeypatch.delenv("NS_RTC_EPOCH", raising=False)
        for key, value in env_patch.items():
            monkeypatch.setenv(key, value)
        rc = run_webview_variation.main(["--phase", "shutdown-stall", "--guest-su-schedule", "as-installed"])
        out = capsys.readouterr().out
        assert rc == 4, env_patch
        assert out.startswith("UNMEASURED:")
        assert "NS_SHUTDOWN_STALL_EXPECT" in out and "NS_RTC_EPOCH" in out


def test_shutdown_stall_documented_epochs_match_import_source_schedule() -> None:
    """Verify the documented stall and healthy NS_RTC_EPOCH pins against the 'scpp' 1756 rule."""
    import datetime
    from sse2e import guest_software_update as gsu

    # Exact 'scpp' 1756 payload from macos922-import-source.dsk: flags=0x0000c000, mask=0x0020,
    # first-boot stamp 2026-07-30 18:07:12 (weekly Sat from 18:07).
    raw = bytes.fromhex("0000c000002007ea0007001e00120007000c0005")
    sched = gsu.parse_record(raw)
    mac_epoch = datetime.datetime(1904, 1, 1)
    assert sched.fires_at(mac_epoch + datetime.timedelta(seconds=3877531200)) is True
    assert sched.fires_at(mac_epoch + datetime.timedelta(seconds=3879103029)) is False


def test_exchange_launch_to_finder_detects_admission_timeout(monkeypatch, tmp_path) -> None:
    import json
    import pytest
    import run_siliconsheep_exchange_disk as exchange
    from sse2e import siliconsheep

    class FakeProc:
        def __init__(self, rc):
            self._rc = rc

        def poll(self):
            return self._rc

    class FakeReader:
        def __init__(self, _proc, output):
            self._output = output

        def text(self):
            return self._output

    class FakeAdapter:
        def __init__(self, proc):
            self._proc = proc

        def launch(self, _vm_id, _overlays):
            return self._proc

    monkeypatch.setattr(exchange.installer, "wait_for_packaged_boot_log", lambda *_a, **_kw: None)
    monkeypatch.setattr(exchange.installer, "ACTIVE_LAUNCHES", [])

    # 1) Packaged app exits 3 after emitting admissionTimedOut=true, code=76.
    stopped_event = json.dumps({
        "admissionTimedOut": True,
        "code": 76,
        "event": "stopped",
        "id": "vm-1",
        "softwareUpdateSchedule": None,
    })
    monkeypatch.setattr(
        exchange.run_newworld, "OutputReader", lambda proc: FakeReader(proc, stopped_event + "\n")
    )
    with pytest.raises(exchange.BootAdmissionTimeout, match="admission timed out"):
        exchange.launch_to_finder(FakeAdapter(FakeProc(3)), "vm-1", tmp_path, tmp_path, None, 5900)

    # 2) Direct rc=76 without JSON event.
    monkeypatch.setattr(exchange.run_newworld, "OutputReader", lambda proc: FakeReader(proc, ""))
    with pytest.raises(exchange.BootAdmissionTimeout, match="76"):
        exchange.launch_to_finder(FakeAdapter(FakeProc(76)), "vm-1", tmp_path, tmp_path, None, 5900)

    # 3) Ordinary non-admission failure still raises plain AcceptanceError (not BootAdmissionTimeout).
    crash_event = json.dumps({
        "admissionTimedOut": False,
        "code": 1,
        "event": "stopped",
        "id": "vm-1",
    })
    monkeypatch.setattr(
        exchange.run_newworld, "OutputReader", lambda proc: FakeReader(proc, crash_event + "\n")
    )
    with pytest.raises(siliconsheep.AcceptanceError) as exc_info:
        exchange.launch_to_finder(FakeAdapter(FakeProc(3)), "vm-1", tmp_path, tmp_path, None, 5900)
    assert not isinstance(exc_info.value, exchange.BootAdmissionTimeout)


def test_webview_variation_reports_admission_timeout_without_traceback(monkeypatch, tmp_path, capsys) -> None:
    import contextlib
    import run_siliconsheep_exchange_disk as exchange

    source = tmp_path / "source.dsk"
    source.write_bytes(b"disk-image")
    package_binary = tmp_path / "SiliconSheep"
    package_binary.write_text("#!/bin/sh\n")
    emulator = tmp_path / "SheepShaver"
    emulator.write_text("#!/bin/sh\n")

    monkeypatch.setattr(
        run_webview_variation,
        "su_import_source",
        lambda src, _work, _mode: (src, None),
    )

    def raise_timeout(*_a, **_kw):
        raise exchange.BootAdmissionTimeout(
            "Exchange Disk boot admission timed out before publishing a boot log "
            "(admissionTimedOut=True, code=76)"
        )

    monkeypatch.setattr(run_webview_variation, "prepare_guest_fixture", raise_timeout)
    import run_newworld
    monkeypatch.setattr(run_newworld, "HostExclusiveLease", lambda **_kw: contextlib.nullcontext())

    rc = run_webview_variation.main([
        "--phase", "host-3d-policy",
        "--work", str(tmp_path / "work"),
        "--source", str(source),
        "--package-binary", str(package_binary),
        "--emulator", str(emulator),
    ])
    captured = capsys.readouterr()
    assert rc == 4
    assert "FATAL-HARNESS:" in captured.out
    assert "UNMEASURED(boot-admission-timeout)" in captured.out
    assert "admission timed out" in captured.out
    assert "Traceback" not in captured.err


def test_run_wdio_hands_wdio_this_runs_claimed_webdriver_port(monkeypatch) -> None:
    """#3683: every WebView variation's wdio gets its own claimed TAURI_WEBDRIVER_PORT."""
    from sse2e import ports

    seen: dict[str, str] = {}

    class Done:
        returncode = 0

    def fake_run(command, *, cwd, env):
        seen.update(env)
        return Done()

    monkeypatch.setattr(ports, "webdriver_port", lambda: 4463)
    monkeypatch.setattr(run_webview_variation.subprocess, "run", fake_run)
    run_webview_variation.run_wdio({"NS_SILICONSHEEP_UI_TEST_PHASE": "console-optical"})
    assert seen["TAURI_WEBDRIVER_PORT"] == "4463"
    assert seen["NS_SILICONSHEEP_UI_TEST_PHASE"] == "console-optical"


def test_golden_path_webview_env_carries_the_claimed_port(monkeypatch) -> None:
    from sse2e import ports

    monkeypatch.delenv("TAURI_WEBDRIVER_PORT", raising=False)
    monkeypatch.setattr(ports, "webdriver_port", lambda: 4464)
    env = run_golden_path.webview_env({"HOME": "/x"}, "console-lifecycle")
    assert env["TAURI_WEBDRIVER_PORT"] == "4464"
    assert env["NS_SILICONSHEEP_UI_TEST_PHASE"] == "console-lifecycle"


def test_run_wdio_turns_a_missing_port_into_a_variation_error(monkeypatch) -> None:
    """#3697 review: exhaustion/malformed pin is a printed harness error, never a traceback."""
    import pytest
    from sse2e import ports

    def unavailable():
        raise ports.PortUnavailable("FATAL-HARNESS: no free WebDriver port in 4450-4499")

    monkeypatch.delenv("TAURI_WEBDRIVER_PORT", raising=False)
    monkeypatch.setattr(ports, "webdriver_port", unavailable)
    monkeypatch.setattr(run_webview_variation.subprocess, "run",
                        lambda *a, **k: (_ for _ in ()).throw(AssertionError("wdio must not start")))
    with pytest.raises(run_webview_variation.VariationError, match="FATAL-HARNESS"):
        run_webview_variation.run_wdio({})


def test_golden_path_webview_stage_without_a_port_is_unmeasured(monkeypatch, tmp_path) -> None:
    import pytest
    from sse2e import ports

    def unavailable():
        raise ports.PortUnavailable("FATAL-HARNESS: no free WebDriver port in 4450-4499")

    monkeypatch.delenv("TAURI_WEBDRIVER_PORT", raising=False)
    monkeypatch.setattr(ports, "webdriver_port", unavailable)
    stage = next(s for s in run_golden_path.STAGES if s.kind == "webview")
    with pytest.raises(run_golden_path.StageUnmeasured) as refusal:
        run_golden_path.run_stage(stage, base_env={}, library=tmp_path, work=tmp_path,
                                  iso=tmp_path / "x.iso", package_binary=tmp_path / "app",
                                  emulator=tmp_path / "emu")
    assert refusal.value.reason == "webdriver-port-unavailable"


def test_exchange_copy_requires_stopped_identity_and_exact_guest_bytes(monkeypatch, tmp_path):
    import pytest
    from sse2e import hfs_extract
    lane = run_webview_variation
    receipt = {"vmId": tmp_path.name, "finalProductState": "Running"}
    reads = []

    def extract(disk, name):
        assert disk == tmp_path / "exchange.dsk"
        reads.append(name)
        return "/" + name, (payload if name.endswith(" copy") else lane.EXCHANGE_BYTES), []

    monkeypatch.setattr(hfs_extract, "extract_unique_data_file", extract)
    with pytest.raises(lane.VariationError, match="stopped"):
        lane.verify_exchange_copy(tmp_path, receipt)
    assert not reads
    receipt["finalProductState"] = "Stopped"
    payload = b"x" * len(lane.EXCHANGE_BYTES)
    with pytest.raises(lane.VariationError, match="bytes"):
        lane.verify_exchange_copy(tmp_path, receipt)
    payload = lane.EXCHANGE_BYTES
    assert lane.verify_exchange_copy(tmp_path, receipt) == 167936
