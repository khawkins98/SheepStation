"""Offline unit tests for run_printer_922.py (#69 foreground-qualified Finder navigation)."""

from __future__ import annotations

import json
import sys
from pathlib import Path
from types import SimpleNamespace

import pytest

E2E_DIR = Path(__file__).resolve().parents[1]
if str(E2E_DIR) not in sys.path:
    sys.path.insert(0, str(E2E_DIR))

import run_net_fetch_922 as nf  # noqa: E402
import run_printer_922 as pr  # noqa: E402
from sse2e import finder as finder_mod  # noqa: E402
from sse2e import uidump  # noqa: E402


def _record_snapshot_request(transport, monkeypatch) -> str | None:
    seen: list[str | None] = []

    def fake_snapshot(dump_dir, timeout=5.0):
        seen.append("foreground-v1" if uidump._foreground_requests.get() else None)
        return uidump.Snapshot({"nonce": "n", "windows": []})

    monkeypatch.setattr(uidump, "snapshot", fake_snapshot)
    transport.snapshot(timeout=1.0)
    return seen[0]


def test_open_printer_folder_uses_foreground_qualified_transport_when_armed(monkeypatch, tmp_path):
    """Positive control (#69): armed boot drives Finder steps through foreground-v1 transport."""
    drivers = []
    steps = []

    def fake_close(driver, **_kw):
        drivers.append(driver)
        steps.append(("close", _record_snapshot_request(driver._explicit_transport, monkeypatch)))

    def fake_open_path(driver, path, **_kw):
        drivers.append(driver)
        steps.append(("open", tuple(path), _record_snapshot_request(driver._explicit_transport, monkeypatch)))

    monkeypatch.setattr(finder_mod, "close_to_desktop", fake_close)
    monkeypatch.setattr(finder_mod, "open_path", fake_open_path)

    runner = SimpleNamespace(dump_dir=tmp_path, extra_env={"NS_UI_FOREGROUND_SNAPSHOT": "1"})
    pr.open_printer_folder(runner, SimpleNamespace(), tmp_path)

    assert len(drivers) == 2
    assert drivers[0]._explicit_transport.qualified is True
    assert drivers[1]._explicit_transport.qualified is True
    assert steps == [
        ("close", "foreground-v1"),
        ("open", ("SheepStation Guest Tools", "SheepStation Printer"), "foreground-v1"),
    ]


@pytest.mark.parametrize("env", [None, {}, {"NS_UI_FOREGROUND_SNAPSHOT": "0"}])
def test_open_printer_folder_stays_ordinary_when_unarmed(monkeypatch, tmp_path, env):
    """Negative control (#69): unarmed boot never requests foreground-v1."""
    drivers = []
    monkeypatch.setattr(finder_mod, "close_to_desktop", lambda d, **_kw: drivers.append(d))
    monkeypatch.setattr(finder_mod, "open_path", lambda d, _p, **_kw: drivers.append(d))

    runner = SimpleNamespace(dump_dir=tmp_path)
    if env is not None:
        runner.extra_env = env

    pr.open_printer_folder(runner, SimpleNamespace(), tmp_path)

    assert len(drivers) == 2
    assert drivers[0]._explicit_transport.qualified is False
    assert _record_snapshot_request(drivers[0]._explicit_transport, monkeypatch) is None


def test_open_printer_folder_maps_refused_qualification_to_observation_unavailable(monkeypatch, tmp_path):
    """Refused foreground qualification raises ObservationUnavailable (never FAIL)."""

    def refused_close(*_a, **_kw):
        raise nf.CensusUnmeasured("guest refused foreground-qualified snapshot")

    monkeypatch.setattr(finder_mod, "close_to_desktop", refused_close)
    runner = SimpleNamespace(dump_dir=tmp_path, extra_env={"NS_UI_FOREGROUND_SNAPSHOT": "1"})

    with pytest.raises(nf.ObservationUnavailable) as info:
        pr.open_printer_folder(runner, SimpleNamespace(), tmp_path)
    assert isinstance(info.value.__cause__, nf.CensusUnmeasured)

    # Negative control: an authenticated Finder failure stays FinderOpenError (FAIL).
    def timed_out(*_a, **_kw):
        raise finder_mod.FinderOpenError(
            "Finder did not open folder", step="finder_open_printer", timeout=20.0, attempts=2
        )

    monkeypatch.setattr(finder_mod, "close_to_desktop", lambda *_a, **_kw: None)
    monkeypatch.setattr(finder_mod, "open_path", timed_out)
    with pytest.raises(finder_mod.FinderOpenError):
        pr.open_printer_folder(runner, SimpleNamespace(), tmp_path)


@pytest.mark.parametrize("modal", [False, True])
def test_run_printer_922_refuses_unsafe_launch(monkeypatch, tmp_path, modal, virtual_time):
    """Distinguish unavailable qualification from observed focus loss before Setup."""
    gt_img = tmp_path / "guest-tools.img"
    gt_img.write_bytes(b"guest-tools")
    src_disk = tmp_path / "source.dsk"
    src_disk.write_bytes(b"disk")
    artifacts = tmp_path / "artifacts"

    class FakeRunner:
        def __init__(self, *a, **kw):
            self.dump_dir = tmp_path / "dumps"
            self.dump_dir.mkdir(exist_ok=True)
            self.extra_env = kw.get("extra_env") or {}
            self.label = ""

        def __enter__(self):
            return self

        def __exit__(self, *a):
            return False

        def start(self):
            return None

        def vnc_port(self):
            return 5900

        def attach_console(self, *_a, **_kw):
            return FakeLeaseClient(self, FakeVnc(5900))

        def terminate(self):
            return None

    class FakeVnc:
        def __init__(self, port):
            self.port = port

        def close(self):
            return None

    class FakeLeaseClient:
        def __init__(self, _runner, inner):
            self.inner = inner

        def click(self, *_a):
            return None

        def close(self):
            return None

    monkeypatch.setattr(nf, "_shared_boot_admission", lambda: {"mode": "shared"})
    monkeypatch.setattr(nf, "_clone_disk", lambda _s, dst: dst.write_bytes(b"clone"))
    monkeypatch.setattr(nf, "_apply_su_schedule", lambda *_a, **_kw: None)
    monkeypatch.setattr(nf, "_validate_provenance", lambda _r: (None, {}, {}))
    monkeypatch.setattr(nf, "_await_finder_answers", lambda *_a, **_kw: 0.1)
    monkeypatch.setattr(nf, "capture_evidence", lambda *_a, **_kw: None)
    monkeypatch.setattr(pr, "wait_for_port", lambda *_a, **_kw: True)
    monkeypatch.setattr(pr.drive, "_await_ready", lambda *_a, **_kw: True)
    monkeypatch.setattr(pr.waits, "restore_settle", lambda *_a, **_kw: None)
    monkeypatch.setattr(
        pr.sheep_assets,
        "resolve",
        lambda _name: SimpleNamespace(ok=True, path=src_disk),
    )
    monkeypatch.setattr(pr, "SlotRunner", FakeRunner)
    monkeypatch.setattr(pr, "Vnc", FakeVnc)
    monkeypatch.setattr(pr, "LeaseBoundClient", FakeLeaseClient)
    monkeypatch.setattr(pr.UiDriver, "snapshot", lambda *_a, **_kw: SimpleNamespace(front_app="Finder"))
    monkeypatch.setattr(
        finder_mod,
        "close_to_desktop",
        lambda *_a, **_kw: (_ for _ in ()).throw(nf.CensusUnmeasured("refused foreground-v1")),
    )

    if modal:
        from test_finder import FakeClock, FakeDriver, _snap, _win

        driver = FakeDriver([
            _snap([_win("SheepStation Printer")], ticks=1),
            _snap([_win("Unexpected", is_dialog=True)], modal=True, front_dialog_record=True, ticks=2),
        ], clock=FakeClock())
        monkeypatch.setattr(pr, "open_printer_folder", lambda *a, **kw: driver)
        virtual_time(finder_mod)

    args = SimpleNamespace(
        mode="on",
        slot=2,
        artifact_dir=artifacts,
        guest_tools_img=gt_img,
        managed_gs_dir=None,
    )
    rc = pr.run(args)
    result = json.loads((artifacts / "result.json").read_text())

    assert rc == 1
    if modal:
        assert result["verdict"] == "FAIL"
        assert "stale or changed focus" in result["error"]
        assert [event[:2] for event in driver.vnc.events] == [("type", "Setup")]
    else:
        assert result["verdict"] == "UNMEASURED"
        assert "ObservationUnavailable" in result["error"]


def test_printer_922_arms_foreground_snapshot_gate():
    """run_printer_922 must keep NS_UI_FOREGROUND_SNAPSHOT=1 armed in SlotRunner env."""
    src = Path(pr.__file__).read_text()
    assert '"NS_UI_FOREGROUND_SNAPSHOT": "1"' in src


def test_printer_requires_the_named_live_front_button():
    button = SimpleNamespace(type="button", text="Print Test Page", actionable=True)
    done = SimpleNamespace(type="button", text="Done", actionable=True)
    win = SimpleNamespace(title="", active=True, is_dialog=True, items=[done, button])
    snap = SimpleNamespace(front_window=lambda: win, clickable=lambda w: True)
    calls = []

    def wait(predicate, **kwargs):
        win.active = False
        assert not predicate(snap)
        win.active = True
        button.actionable = False
        assert not predicate(snap)
        button.actionable = True
        assert predicate(snap)
        return snap

    driver = SimpleNamespace(wait_for=wait, click_item=lambda **kwargs: calls.append(kwargs))
    pr._click_printer_button(driver, "Print Test Page", "done", step="ready")
    assert calls == [dict(snap=snap, type="button", text="Print Test Page", actionable=True)]
