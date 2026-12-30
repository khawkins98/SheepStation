"""Offline unit tests for Layer-4 ``sse2e.journey`` (#3537)."""
from __future__ import annotations

import ast
import json
from pathlib import Path
from types import SimpleNamespace

import pytest

from sse2e import driver as driver_mod, failure_bundle, guards, journey, ocr, session as session_mod
from sse2e import shared_driver, uidump, waits
import test_newworld_benchmark as bench_tests


@pytest.fixture
def slot_fixture(tmp_path, monkeypatch):
    return bench_tests.owned_slot.__wrapped__(tmp_path, monkeypatch)

E2E_DIR = Path(__file__).resolve().parents[1]


def _imported_top_modules(path: Path) -> set[str]:
    tree = ast.parse(path.read_text(encoding="utf-8"), filename=str(path))
    found: set[str] = set()
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            for alias in node.names:
                found.add(alias.name.split(".")[0])
        elif isinstance(node, ast.ImportFrom) and node.module:
            found.add(node.module.split(".")[0])
    return found


class _FakeClock:
    def __init__(self, start: float = 0.0) -> None:
        self.now = start
        self.sleeps: list[float] = []

    def __call__(self) -> float:
        return self.now

    def sleep(self, seconds: float) -> None:
        s = max(0.0, seconds)
        self.sleeps.append(s)
        self.now += s


class _FakeVnc:
    def __init__(self) -> None:
        self.events: list[tuple] = []
        self._guest_geometry: tuple[int, int] | None = None

    def set_guest_geometry(self, width, height) -> None:
        self._guest_geometry = (int(width), int(height)) if width and height else None

    def key(self, name: str) -> None:
        self.events.append(("key", name))

    def type_text(self, text: str, delay: float = 0.0) -> None:
        self.events.append(("type", text, delay))

    def click(self, x: int, y: int, settle: float = 0.2) -> None:
        self.events.append(("click", x, y, settle))

    def capture(self, path: str) -> None:
        Path(path).write_bytes(b"\x89PNG\r\n\x1a\nfakepng")


def _snap(title: str = "Desktop", *, role: str = "desktop", nonce: str = "n1") -> uidump.Snapshot:
    return uidump.Snapshot(
        {
            "nonce": nonce,
            "frontWindowIndex": 0,
            "screen": {"width": 640, "height": 480},
            "foregroundProcess": {"name": "Finder", "typeHex": "464e4452", "signatureHex": "4d414353"},
            "menuBar": {"menus": [{"title": "Apple"}, {"title": "File"}, {"title": "Special"}]},
            "windows": [
                {
                    "index": 0,
                    "title": title,
                    "windowClass": "document",
                    "role": role,
                    "visible": True,
                    "active": True,
                    "isDialog": False,
                    "contentBounds": {"left": 0, "top": 20, "right": 640, "bottom": 480},
                    "structBounds": {"left": 0, "top": 0, "right": 640, "bottom": 480},
                    "items": [],
                }
            ],
        }
    )


class _FakeTransport:
    def __init__(self, snap: uidump.Snapshot) -> None:
        self.snap = snap

    def snapshot(self, timeout: float = 5.0) -> uidump.Snapshot:
        del timeout
        return self.snap


class _FakeSession:
    def __init__(self, *, log_text: str = "", artifacts_dir: Path | None = None) -> None:
        self._log_text = log_text
        self.artifacts_dir = artifacts_dir
        self.profile = "newworld-e2e-v0228"
        self.lease_identity = {
            "emu_pid": 9999,
            "start": "1732946400",
            "rundir": "/tmp/ss-slot-3/runs/r1",
            "wrapper_pid": 9990,
            "label": "slot-3",
            "valid": True,
        }

    def verify(self, *, require_live: bool = True) -> None:
        del require_live

    def action(self, cb):
        return cb()

    def log_text(self) -> str:
        return self._log_text

    def is_running(self) -> bool:
        return True


def test_journey_module_has_strictly_downward_imports():
    imports = _imported_top_modules(E2E_DIR / "sse2e" / "journey.py")
    assert not any(name.startswith("run_") for name in imports)


def test_journey_spec_rejects_empty_and_duplicate_steps():
    with pytest.raises(ValueError, match="non-empty"):
        journey.JourneySpec(name="", steps=(journey.JourneyStep("a", lambda _c: None),))
    with pytest.raises(ValueError, match="at least one step"):
        journey.JourneySpec(name="empty", steps=())
    with pytest.raises(ValueError, match="duplicate"):
        journey.JourneySpec(
            name="dup",
            steps=(
                journey.JourneyStep("same", lambda _c: None),
                journey.JourneyStep("same", lambda _c: None),
            ),
        )


def test_capture_uses_implicit_session_transport_even_with_a_dump_dir(tmp_path, monkeypatch):
    sess = _FakeSession(artifacts_dir=tmp_path)
    sess.dump_dir = tmp_path / "ui"
    snap = _snap()
    sess.snapshot = _FakeTransport(snap).snapshot
    driver = driver_mod.UiDriver(session=sess, vnc=_FakeVnc())

    def unexpected_file_poll(*_args, **_kwargs):
        pytest.fail("journey evidence bypassed the driver's snapshot transport")

    monkeypatch.setattr(uidump, "snapshot", unexpected_file_poll)
    assert journey.capture_state(driver.vnc, sess.dump_dir, tmp_path, "driver",
                                 runner=sess, driver=driver) is snap
    assert (tmp_path / "driver.json").is_file()


def test_journey_runner_executes_steps_captures_and_records_timings(tmp_path):
    clock = _FakeClock(start=10.0)
    artifacts = tmp_path / "artifacts"
    artifacts.mkdir()
    sess = _FakeSession(
        log_text="[UI-AUTH] AF0-LIVE to=0000\n",
        artifacts_dir=artifacts,
    )
    vnc = _FakeVnc()
    drv = driver_mod.UiDriver(
        session=sess,
        vnc=vnc,
        snapshot_transport=_FakeTransport(_snap()),
        artifacts_dir=artifacts,
        clock=clock,
        sleep=clock.sleep,
    )
    ctx = journey.JourneyContext(
        session=sess,
        driver=drv,
        artifacts_dir=artifacts,
        clock=clock,
        sleep=clock.sleep,
    )

    def step_one(c: journey.JourneyContext) -> str:
        c.sleep(1.5)
        c.state["seen_cursor"] = c.log_cursor()
        assert c.finder is not None
        return "step-one-ok"

    def step_two(c: journey.JourneyContext) -> int:
        c.sleep(2.25)
        return 42

    spec = journey.JourneySpec(
        name="fake-happy",
        profile="newworld-e2e-v0228",
        steps=(
            journey.JourneyStep("one", step_one, check_guards=True, capture_after=True, capture_stem="01-one"),
            journey.JourneyStep("two", step_two),
        ),
    )
    res = journey.JourneyRunner().run(spec, ctx)
    assert res.ok is True
    assert res.verdict == "PASS"
    assert res.exit_code == 0
    assert res.elapsed_s == pytest.approx(3.75)
    assert [s.name for s in res.steps] == ["one", "two"]
    assert res.steps[0].elapsed_s == pytest.approx(1.5)
    assert res.steps[0].value == "step-one-ok"
    assert res.steps[1].elapsed_s == pytest.approx(2.25)
    assert res.steps[1].value == 42
    assert (artifacts / "01-one.png").is_file()
    assert (artifacts / "01-one.txt").is_file()
    assert (artifacts / "01-one.json").is_file()
    assert res.to_dict()["verdict"] == "PASS"


@pytest.mark.parametrize("scenario_name,expected_verdict,expected_code", [
    ("guest_exit", "FAIL", 1),
    ("rollover", "UNMEASURED", 4),
])
def test_journey_runner_classifies_real_slot_lease_refusals(
    slot_fixture, monkeypatch, scenario_name, expected_verdict, expected_code
):
    runner, proc, *_ = slot_fixture
    proc.stdout = iter([])
    runner.start()
    trigger, _ = bench_tests.action_exit_scenario(slot_fixture, scenario_name, monkeypatch)

    executed: list[str] = []

    def step_trigger(_ctx: journey.JourneyContext) -> None:
        executed.append("trigger")
        trigger()
        runner.verify(require_live=True)

    def step_never(_ctx: journey.JourneyContext) -> None:
        executed.append("never")

    spec = journey.JourneySpec(
        name="lease-test",
        steps=(
            journey.JourneyStep("trigger", step_trigger),
            journey.JourneyStep("after", step_never),
        ),
    )
    res = journey.JourneyRunner().run(spec, journey.JourneyContext(session=runner))
    assert executed == ["trigger"]
    assert res.verdict == expected_verdict
    assert res.exit_code == expected_code
    assert res.failed_step == "trigger"
    assert res.lease_refusal is not None


def test_journey_runner_handles_guard_trip_ocr_unmeasured_and_step_bundle(tmp_path):
    artifacts = tmp_path / "artifacts"
    artifacts.mkdir()
    sess = _FakeSession(
        log_text="[UI-AUTH] AF0-LIVE to=000a\n",
        artifacts_dir=artifacts,
    )
    drv = driver_mod.UiDriver(
        session=sess,
        vnc=_FakeVnc(),
        snapshot_transport=_FakeTransport(_snap()),
        artifacts_dir=artifacts,
    )
    ctx = journey.JourneyContext(session=sess, driver=drv, artifacts_dir=artifacts)

    # 1. GuardTrippedError -> FAIL with failure bundle dir
    spec_guard = journey.JourneySpec(
        name="guard-trip",
        steps=(journey.JourneyStep("check", lambda _c: None, check_guards=True),),
    )
    res_guard = journey.JourneyRunner().run(spec_guard, ctx)
    assert res_guard.verdict == "FAIL"
    assert res_guard.exit_code == 1
    assert res_guard.bundle_dir is not None and res_guard.bundle_dir.is_dir()

    # 2. OcrUnmeasured -> UNMEASURED (exit 4)
    spec_ocr = journey.JourneySpec(
        name="ocr-unmeasured",
        steps=(
            journey.JourneyStep(
                "ocr_step",
                lambda _c: (_ for _ in ()).throw(ocr.OcrUnmeasured("tesseract missing")),
            ),
        ),
    )
    res_ocr = journey.JourneyRunner().run(spec_ocr, ctx)
    assert res_ocr.verdict == "UNMEASURED"
    assert res_ocr.exit_code == 4

    # A missing driver library is about this checkout, not the guest.
    def _no_library(_c):
        raise shared_driver.SharedDriverError("library missing")

    res_lib = journey.JourneyRunner().run(
        journey.JourneySpec(name="lib", steps=(journey.JourneyStep("menu", _no_library),)), ctx)
    assert (res_lib.verdict, res_lib.exit_code) == ("UNMEASURED", 4)

    # 3. Generic RuntimeError captures a failure bundle via UiDriver.capture_failure
    spec_err = journey.JourneySpec(
        name="boom",
        steps=(
            journey.JourneyStep(
                "explode",
                lambda _c: (_ for _ in ()).throw(RuntimeError("unexpected dialog")),
            ),
        ),
    )
    res_err = journey.JourneyRunner().run(spec_err, ctx)
    assert res_err.verdict == "FAIL"
    assert res_err.exit_code == 1
    assert res_err.bundle_dir is not None and res_err.bundle_dir.is_dir()
    meta = json.loads((res_err.bundle_dir / "bundle.json").read_text())
    assert meta["step"] == "explode"
    assert "unexpected dialog" in meta["reason"]

    # 4. GuardTrippedError with UNMEASURED severity -> UNMEASURED (exit 4)
    unmeasured_finding = guards.GuardFinding(
        guard="dserr",
        severity="refusal",
        verdict_class="UNMEASURED",
        code="dserr-unmeasured",
        message="no sample",
    )
    spec_unm = journey.JourneySpec(
        name="guard-unmeasured",
        steps=(
            journey.JourneyStep(
                "unmeasured",
                lambda _c: (_ for _ in ()).throw(guards.GuardTrippedError([unmeasured_finding])),
            ),
        ),
    )
    res_unm = journey.JourneyRunner().run(spec_unm, ctx)
    assert res_unm.verdict == "UNMEASURED"
    assert res_unm.exit_code == 4

    # 5. GuestExitedError -> FAIL (exit 1)
    spec_exit = journey.JourneySpec(
        name="guest-exited",
        steps=(
            journey.JourneyStep(
                "wait",
                lambda _c: (_ for _ in ()).throw(
                    waits.GuestExitedError("exited", step="wait", bundle=failure_bundle.FailureBundle(
                        bundle_dir=tmp_path / "b",
                        bundle_json_path=tmp_path / "b" / "bundle.json",
                        metadata={},
                        artifacts={},
                    ))
                ),
            ),
        ),
    )
    res_exit = journey.JourneyRunner().run(spec_exit, ctx)
    assert res_exit.verdict == "FAIL"
    assert res_exit.exit_code == 1


def test_ab_schedule_and_shared_verdict_helpers(tmp_path):
    assert journey.ab_schedule(3) == ("A", "B", "B", "A", "A", "B")
    with pytest.raises(ValueError):
        journey.ab_schedule(0)

    # record_pass + write_result
    res_pass: dict[str, object] = {}
    runner_ok = SimpleNamespace(
        slot_outcome=lambda: {"exit": 0, "timed_out": False},
        report_log=lambda _r, refresh=False: "log line\n",
    )
    journey.record_pass(runner_ok, res_pass)
    journey.write_result(tmp_path, res_pass)
    written = json.loads((tmp_path / "result.json").read_text())
    assert written["verdict"] == "PASS"
    assert written["slot_outcome"]["exit"] == 0

    # report_failure: OcrUnmeasured -> INCONCLUSIVE (4)
    ocr_dir = tmp_path / "ocr_fail"
    ocr_dir.mkdir()
    res_ocr: dict[str, object] = {}
    code_ocr = journey.report_failure(
        runner_ok,
        ocr_dir,
        res_ocr,
        ocr.OcrUnmeasured("no tesseract"),
        label="OCR test",
        log_name="boot.log",
    )
    assert code_ocr == 4
    assert res_ocr["verdict"] == "INCONCLUSIVE"
    assert (ocr_dir / "boot.log").read_text() == "log line\n"
    # refresh_failure must be a no-op for INCONCLUSIVE
    journey.refresh_failure(runner_ok, ocr_dir, res_ocr, log_name="boot.log")

    # report_failure: LifecycleLeaseNotPublished -> INCONCLUSIVE (4), no boot log written
    lease_dir = tmp_path / "lease_fail"
    lease_dir.mkdir()
    res_lease: dict[str, object] = {}
    code_lease = journey.report_failure(
        runner_ok,
        lease_dir,
        res_lease,
        session_mod.LifecycleLeaseNotPublished("missing"),
        label="Lease test",
        log_name="boot.log",
    )
    assert code_lease == 4
    assert res_lease["verdict"] == "INCONCLUSIVE"
    assert not (lease_dir / "boot.log").exists()

    # report_failure + refresh_failure: regular FAIL -> exit 1
    fail_dir = tmp_path / "guest_fail"
    fail_dir.mkdir()
    res_fail: dict[str, object] = {}
    logs = iter(["first log\n", "refreshed log\n"])
    runner_fail = SimpleNamespace(
        slot_outcome=lambda: {"exit": 70, "timed_out": False},
        report_log=lambda r, refresh=False: (
            r.update(slot_outcome={"exit": 70, "timed_out": False}),
            next(logs),
        )[1],
    )
    code_fail = journey.report_failure(
        runner_fail,
        fail_dir,
        res_fail,
        RuntimeError("boom"),
        label="Guest test",
        log_name="boot.log",
    )
    assert code_fail == 1
    assert (fail_dir / "boot.log").read_text() == "first log\n"
    journey.refresh_failure(runner_fail, fail_dir, res_fail, log_name="boot.log")
    assert (fail_dir / "boot.log").read_text() == "refreshed log\n"


def test_validate_provenance_and_validated_asset_sha(tmp_path, monkeypatch):
    asset = tmp_path / "apps.dsk"
    asset.write_bytes(b"apps")
    sha = journey.validated_asset_sha(asset, "NS_TEST_EXPECTED_SHA")
    monkeypatch.setenv("NS_TEST_EXPECTED_SHA", sha)
    assert journey.validated_asset_sha(asset, "NS_TEST_EXPECTED_SHA") == sha
    monkeypatch.setenv("NS_TEST_EXPECTED_SHA", "deadbeef")
    with pytest.raises(RuntimeError, match="asset changed"):
        journey.validated_asset_sha(asset, "NS_TEST_EXPECTED_SHA")

    no_dir_runner = SimpleNamespace(run_dir=None)
    with pytest.raises(RuntimeError, match="omitted its launch provenance"):
        journey.validate_provenance(no_dir_runner)

    fake_bin = tmp_path / "SheepShaver"
    fake_bin.write_text("bin")
    fake_runner = SimpleNamespace(
        run_dir=tmp_path,
        launch_metadata=lambda: {"binary": str(fake_bin), "git_head": "a" * 40},
    )
    monkeypatch.setattr(
        session_mod,
        "validate_launch_provenance",
        lambda _launch: (fake_bin, {"binary_sha256": "bin123", "git_revision": "rev123"}),
    )
    monkeypatch.setenv("NS_E2E_WORKLOAD_EXPECTED_BINARY_SHA256", "bin123")
    with pytest.raises(RuntimeError, match="partial workload batch provenance"):
        journey.validate_provenance(fake_runner)

    monkeypatch.setenv("NS_E2E_WORKLOAD_EXPECTED_GIT_REVISION", "rev123")
    b, meta, _ = journey.validate_provenance(fake_runner)
    assert b == fake_bin and meta["binary_sha256"] == "bin123"

    monkeypatch.setenv("NS_E2E_WORKLOAD_EXPECTED_BINARY_SHA256", "other")
    with pytest.raises(RuntimeError, match="different emulator binary"):
        journey.validate_provenance(fake_runner)
