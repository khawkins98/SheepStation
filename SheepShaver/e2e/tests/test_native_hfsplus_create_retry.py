"""Bounded retry of `hdiutil create` in native-hfsplus.py.

The offline `make e2e-test` run of test_software_stage_cache failed twice on
2026-11-06 under host load because `hdiutil create` returned DiskImages error
0xf8da0001; both tests passed alone. These tests pin the retry's limits with a
fake `_run`, so they need no hdiutil and run on any platform.
"""
import importlib.util
from pathlib import Path

import pytest

HELPER = Path(__file__).parents[2] / "tools" / "native-hfsplus.py"
SPEC = importlib.util.spec_from_file_location("native_hfsplus_retry_under_test", HELPER)
native = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(native)

TRANSIENT = ("/usr/bin/hdiutil create ... failed: hdiutil: WARNING: deprecated.\n"
             "hdiutil: create failed - error 0xf8da0001")


class FakeRun:
    """Plays one scripted outcome per call; a failing call may leave a partial file."""

    def __init__(self, generated: Path, outcomes):
        self.generated = generated
        self.outcomes = list(outcomes)
        self.calls = 0

    def __call__(self, argv):
        self.calls += 1
        outcome = self.outcomes.pop(0)
        if outcome == "ok":
            self.generated.write_bytes(b"image")
            return ""
        if outcome == "transient-partial":
            self.generated.write_bytes(b"partial")
            raise native.NativeHfsError(TRANSIENT)
        raise native.NativeHfsError(outcome)


def _retry(monkeypatch, tmp_path, outcomes, *, preexisting=False):
    generated = tmp_path / "out.partial.dmg"
    if preexisting:
        generated.write_bytes(b"not ours")
    fake = FakeRun(generated, outcomes)
    monkeypatch.setattr(native, "_run", fake)
    sleeps = []
    return generated, fake, sleeps, lambda: native._create_with_bounded_retry(
        ["/usr/bin/hdiutil", "create"], generated, sleep=sleeps.append)


def test_transient_code_is_retried_and_the_partial_output_removed(monkeypatch, tmp_path, capsys):
    generated, fake, sleeps, call = _retry(
        monkeypatch, tmp_path, ["transient-partial", "transient-partial", "ok"])
    call()
    assert fake.calls == 3
    assert generated.read_bytes() == b"image"
    assert sleeps == [1.0, 2.0]
    assert "succeeded on attempt 3" in capsys.readouterr().err


def test_other_create_failures_propagate_on_the_first_attempt(monkeypatch, tmp_path):
    _, fake, sleeps, call = _retry(
        monkeypatch, tmp_path, ["hdiutil: create failed - Resource busy"])
    with pytest.raises(native.NativeHfsError, match="Resource busy"):
        call()
    assert fake.calls == 1
    assert sleeps == []


def test_retry_is_bounded_and_names_every_attempt(monkeypatch, tmp_path):
    _, fake, sleeps, call = _retry(monkeypatch, tmp_path, ["transient-partial"] * 3)
    with pytest.raises(native.NativeHfsError, match=r"attempt 3 of 3; earlier: attempt 1"):
        call()
    assert fake.calls == native.CREATE_ATTEMPTS == 3
    assert len(sleeps) == 2


def test_a_preexisting_output_is_never_deleted(monkeypatch, tmp_path):
    # FakeRun's "ok" would overwrite the file, so script transient-then-raise and
    # check the retry left the pre-existing bytes alone between attempts.
    generated, fake, _, call = _retry(
        monkeypatch, tmp_path, [TRANSIENT, "stop"], preexisting=True)
    with pytest.raises(native.NativeHfsError, match="stop"):
        call()
    assert fake.calls == 2
    assert generated.read_bytes() == b"not ours"


def test_create_routes_hdiutil_create_through_the_retry(monkeypatch, tmp_path):
    seen = []

    def record(argv, generated):
        seen.append((argv[:2], generated))
        raise native.NativeHfsError("recorded")

    monkeypatch.setattr(native, "_darwin", lambda: None)
    monkeypatch.setattr(native, "_create_with_bounded_retry", record)
    with pytest.raises(native.NativeHfsError, match="recorded"):
        native.create(tmp_path / "vol.img", 819200, "Name")
    assert seen == [(["/usr/bin/hdiutil", "create"], tmp_path / "vol.img.dmg")]
