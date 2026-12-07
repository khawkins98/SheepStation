"""Offline marker fixtures only; no emulator execution or PRAM acceptance evidence."""

from types import SimpleNamespace

import pytest

import run_pram_roundtrip


# Literal fixture for shared/xpram.cpp's current OldWorld teardown message.
OLDWORLD_SAVE_FIXTURE = (
    "[NVRAM] XPRAM persisted at process teardown (PRAM settings preserved)\n"
)


@pytest.mark.parametrize(
    "lifecycle_ok, log, expected",
    [
        pytest.param(True, OLDWORLD_SAVE_FIXTURE, True, id="current-oldworld-save"),
        pytest.param(True, "", False, id="save-marker-missing"),
        pytest.param(True, "[NVRAM] loaded\n", False, id="load-is-not-save"),
        pytest.param(True, "PRAM settings preserved\n", False, id="nvram-prefix-missing"),
        pytest.param(False, OLDWORLD_SAVE_FIXTURE, False, id="failed-lifecycle-with-save"),
    ],
)
def test_one_boot_save_marker(monkeypatch, tmp_path, lifecycle_ok, log, expected):
    calls = []
    reason = "offline lifecycle-result fixture"

    def lifecycle_fixture(**kwargs):
        calls.append(kwargs)
        return SimpleNamespace(ok=lifecycle_ok, log=log, reason=reason)

    monkeypatch.setattr(run_pram_roundtrip.scenario, "run_lifecycle", lifecycle_fixture)
    prefs = tmp_path / "fixture.prefs"
    assert run_pram_roundtrip.one_boot(prefs, "offline fixture") == (expected, reason)
    assert calls == [{
        "emulator": str(run_pram_roundtrip.EMULATOR),
        "prefs": str(prefs),
        "vncport": run_pram_roundtrip.VNCPORT,
    }]
