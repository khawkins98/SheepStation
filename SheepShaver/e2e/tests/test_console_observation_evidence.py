"""An observer refusal is evidence, never permission to excuse a red/crashed runner."""
import io
import json
from pathlib import Path
from types import SimpleNamespace

import pytest

import run_golden_path as golden
import run_webview_variation as variation


def write_observation(directory, kind="valid"):
    directory.mkdir(exist_ok=True)
    if kind == "missing": return
    if kind == "malformed":
        (directory / "console-harness-refusal.json").write_text("not json")
        return
    (directory / "console-harness-refusal.json").write_text(json.dumps({
        "schema": 1, "state": "console-observer-refusal", "observation": "UNMEASURED",
        "reason": "console-geometry", "detail": "uncertain snapshot", "phase": "console-interaction",
        "terminalOutcome": "not classified by this artifact", "writtenAt": 0 if kind == "stale" else 1,
        "runIdentity": {"emulatorPid": 999 if kind == "foreign" else 123}}))


@pytest.mark.parametrize("code", [1, 2, -11, -6, 139, 134, 137, 143])
@pytest.mark.parametrize("evidence", ["valid", "malformed", "stale", "foreign", "missing"])
def test_variation_red_exit_stays_red_with_observer_evidence(monkeypatch, tmp_path, code, evidence):
    write_observation(tmp_path, evidence)
    monkeypatch.setattr(variation.subprocess, "run", lambda *args, **kwargs: SimpleNamespace(returncode=code))
    with pytest.raises(variation.VariationError, match=f"exited {code}"):
        variation.run_wdio({"NS_PHASE_ARTIFACT_ROOT": str(tmp_path)})


@pytest.mark.parametrize("code", [1, 2, -11, -6, 139, 134, 137, 143])
@pytest.mark.parametrize("evidence", ["valid", "malformed", "stale", "foreign", "missing"])
def test_golden_child_red_exit_stays_red_with_observer_evidence(monkeypatch, tmp_path, code, evidence):
    write_observation(tmp_path, evidence)
    monkeypatch.setattr(golden.subprocess, "Popen", lambda *args, **kwargs:
                        SimpleNamespace(stdout=io.StringIO("FATAL-HARNESS: observation unmeasured\n"), wait=lambda: code))
    with pytest.raises(golden.GoldenPathError, match=f"exited {code}"):
        golden.run(["offline-mocked-child"], cwd=tmp_path)


def test_golden_stage_cannot_reclassify_red_wdio_from_observer_file(monkeypatch, tmp_path):
    write_observation(tmp_path / "artifacts")
    def run(*args, **kwargs):
        raise golden.GoldenPathError("exited -11: WDIO crash after observer refusal")
    monkeypatch.setattr(golden, "run", run)
    stage = next(s for s in golden.STAGES if s.name == "console-interaction")
    with pytest.raises(golden.GoldenPathError, match="exited -11"):
        golden.run_stage(stage, base_env={}, library=tmp_path / "VMs", work=tmp_path,
                         iso=tmp_path / "iso", package_binary=tmp_path / "app", emulator=tmp_path / "emu")


def test_golden_final_receipt_remains_fail_with_observer_evidence(monkeypatch, tmp_path):
    from test_run_golden_path import _main
    write_observation(tmp_path / "artifacts")
    code, record, _ = _main(monkeypatch, tmp_path, lock=("unlocked", "flag false"),
                            stage_error=golden.GoldenPathError("red WDIO; observer refusal is not terminal attribution"))
    assert code != 0 and record["verdict"] == "FAIL"
