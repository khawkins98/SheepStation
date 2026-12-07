"""Offline unit tests for sse2e/failure_bundle.py (schema_version=1 & degraded partial artifacts)."""
from __future__ import annotations

import json
from datetime import datetime, timezone
from types import SimpleNamespace

from PIL import Image

from sse2e import failure_bundle, uidump


def _sample_snapshot() -> uidump.Snapshot:
    return uidump.Snapshot({
        "schemaVersion": 1,
        "backend": "A",
        "screen": {"width": 800, "height": 600, "depth": 32},
        "modalActive": False,
        "frontWindowIndex": 0,
        "windows": [{
            "index": 0,
            "title": "Save",
            "windowClass": "dialog",
            "isDialog": True,
            "active": True,
            "visible": True,
            "contentBounds": {"left": 100, "top": 100, "right": 400, "bottom": 250},
            "structBounds": {"left": 100, "top": 100, "right": 400, "bottom": 250},
            "items": [
                {
                    "index": 1,
                    "type": "button",
                    "text": "Save",
                    "enabled": True,
                    "actionable": True,
                    "rect": {"left": 310, "top": 210, "right": 380, "bottom": 235},
                }
            ],
        }],
    })


class _FakeVnc:
    def capture(self, path: str) -> None:
        Image.new("RGB", (64, 48), (12, 34, 56)).save(path)


def test_capture_failure_bundle_writes_complete_schema_v1(tmp_path):
    snap = _sample_snapshot()
    lease = SimpleNamespace(
        emulator_pid=12345,
        start=1732946400,
        rundir_text="/tmp/ss-slot-6/runs/run-1",
        wrapper_pid=12340,
        label="slot-6",
    )
    log_text = "\n".join([
        "[BOOT] early line",
        "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=900 (15.0s)",
        "[UI-AUTH] AF0-LIVE t_ms=100 phase=0 from=0000 to=ffff",
        "[UI-AUTH] AF0-LIVE t_ms=500 phase=0 from=ffff to=0000",
        "[APP] frontApp='SimpleText' modal=1 win=0x1234 title='Save' ticks=1200",
        "unrelated chatter line",
    ])
    fixed_now = datetime(2026, 11, 30, 6, 0, 0, tzinfo=timezone.utc)

    bundle = failure_bundle.capture_failure_bundle(
        tmp_path,
        step="open file/dialog?",
        reason="timeout waiting for Save dialog",
        verdict_class="FAIL",
        lease=lease,
        vnc=_FakeVnc(),
        snapshot=snap,
        log_text=log_text,
        since_line=1,
        now=fixed_now,
    )

    assert bundle.bundle_dir == (
        tmp_path / "failure-bundles" / "20261130T060000Z-001-open-file-dialog"
    )
    assert bundle.bundle_json_path.is_file()

    meta = json.loads(bundle.bundle_json_path.read_text())
    assert meta["schema_version"] == 1
    assert meta["created_at_utc"] == "2026-11-30T06:00:00Z"
    assert meta["step"] == "open file/dialog?"
    assert meta["reason"] == "timeout waiting for Save dialog"
    assert meta["verdict_class"] == "FAIL"
    assert meta["dserr"] == {"status": "clean", "codes": []}
    assert meta["lease"] == {
        "emu_pid": 12345,
        "start": "1732946400",
        "rundir": "/tmp/ss-slot-6/runs/run-1",
        "wrapper_pid": 12340,
        "label": "slot-6",
        "valid": True,
    }
    assert json.loads((bundle.bundle_dir / "lease.json").read_text()) == meta["lease"]

    for key, filename in [
        ("screenshot", "screenshot.png"),
        ("uidump_text", "uidump.txt"),
        ("snapshot_json", "snapshot.json"),
        ("log_slice", "log_slice.txt"),
        ("lease_json", "lease.json"),
    ]:
        assert meta["artifacts"][key] == {"path": filename, "present": True, "error": None}
        assert (bundle.bundle_dir / filename).is_file()

    assert "'Save'" in (bundle.bundle_dir / "uidump.txt").read_text()
    assert json.loads((bundle.bundle_dir / "snapshot.json").read_text())["backend"] == "A"
    slice_text = (bundle.bundle_dir / "log_slice.txt").read_text()
    assert "[APP] frontApp='SimpleText'" in slice_text
    assert "AF0-LIVE" in slice_text
    assert "[BOOT] early line" not in slice_text  # excluded by since_line=1
    assert "unrelated chatter line" not in slice_text


def test_capture_failure_bundle_increments_seq_in_same_second(tmp_path):
    fixed_now = datetime(2026, 11, 30, 6, 0, 0, tzinfo=timezone.utc)
    b1 = failure_bundle.capture_failure_bundle(
        tmp_path, step="step_a", reason="first", now=fixed_now
    )
    b2 = failure_bundle.capture_failure_bundle(
        tmp_path, step="step_a", reason="second", now=fixed_now
    )
    assert b1.bundle_dir.name == "20261130T060000Z-001-step_a"
    assert b2.bundle_dir.name == "20261130T060000Z-002-step_a"


def test_degraded_partial_artifacts_never_crash_bundle_writer(tmp_path):
    class BrokenVnc:
        def capture(self, _path: str) -> None:
            raise TimeoutError("VNC timed out")

    def broken_snapshot():
        raise TimeoutError("UIDUMP timed out")

    def broken_log():
        raise OSError("boot.log vanished")

    class InvalidLease:
        emu_pid = 999
        start = "1732946400"
        rundir = "/tmp/ss-slot-1/runs/x"

        def verify(self):
            raise RuntimeError("slot lease rolled over")

    bundle = failure_bundle.capture_failure_bundle(
        tmp_path,
        step="../weird/../../step",
        reason="primary wait failure",
        lease=InvalidLease(),
        vnc=BrokenVnc(),
        snapshot_fn=broken_snapshot,
        log_fn=broken_log,
    )

    meta = json.loads(bundle.bundle_json_path.read_text())
    assert meta["schema_version"] == 1
    assert meta["reason"] == "primary wait failure"
    assert meta["lease"]["valid"] is False
    assert meta["dserr"] == {"status": "unmeasured", "codes": []}

    assert meta["artifacts"]["lease_json"]["present"] is True
    for missing in ("screenshot", "uidump_text", "snapshot_json", "log_slice"):
        entry = meta["artifacts"][missing]
        assert entry["present"] is False
        assert entry["error"]
    assert "VNC timed out" in meta["artifacts"]["screenshot"]["error"]
    assert "UIDUMP timed out" in meta["artifacts"]["uidump_text"]["error"]
    assert "boot.log vanished" in meta["artifacts"]["log_slice"]["error"]


def test_uidump_render_failure_still_preserves_snapshot_json(tmp_path):
    class PartialSnap:
        raw = {"backend": "A", "windows": []}

        def render(self):
            raise ValueError("malformed window rect")

    bundle = failure_bundle.capture_failure_bundle(
        tmp_path, step="render_bug", reason="broken render", snapshot=PartialSnap()
    )
    assert bundle.artifacts["uidump_text"]["present"] is False
    assert "malformed window rect" in bundle.artifacts["uidump_text"]["error"]
    assert bundle.artifacts["snapshot_json"]["present"] is True
    assert json.loads((bundle.bundle_dir / "snapshot.json").read_text()) == {
        "backend": "A",
        "windows": [],
    }


def test_analyze_dserr_distinguishes_init_from_error_codes():
    init_only = (
        "[UI-AUTH] AF0-LIVE t_ms=0 phase=0 from=none to=0000\n"
        "[UI-AUTH] AF0-LIVE t_ms=1200 phase=0 from=0000 to=ffff\n"
        "[UI-AUTH] AF0-LIVE t_ms=9000 phase=0 from=ffff to=0000\n"
    )
    assert failure_bundle.analyze_dserr(init_only).status == "clean"
    assert failure_bundle.analyze_dserr(init_only).codes == []

    unsettled_init = "[UI-AUTH] AF0-LIVE t_ms=1200 phase=0 from=0000 to=ffff\n"
    assert failure_bundle.analyze_dserr(unsettled_init).status == "unmeasured"

    err_log = init_only + "[UI-AUTH] AF0-LIVE t_ms=15000 phase=1 from=0000 to=000a\n"
    err = failure_bundle.analyze_dserr(err_log)
    assert err.status == "error"
    assert err.codes == ["000a"]

    snap_err = SimpleNamespace(raw={"dserrCode": {"status": "readable", "valueHex": "0003"}})
    snap_summary = failure_bundle.analyze_dserr(init_only, snapshot=snap_err)
    assert snap_summary.status == "error"
    assert snap_summary.codes == ["0003"]


def test_analyze_dserr_handles_af0_live_cap_and_post_cap_confirmations():
    capped_only = (
        "[UI-AUTH] AF0-LIVE t_ms=0 phase=0 from=none to=0000\n"
        "[UI-AUTH] AF0-LIVE CAP lines=256 dropped=12\n"
    )
    res_uncertain = failure_bundle.analyze_dserr(capped_only)
    assert res_uncertain.status == "unmeasured"
    assert res_uncertain.codes == []
    assert res_uncertain.samples == ["0000"]

    # HOLD=0000 after CAP does not certify clean on its own without exit BYTES / snapshot.
    capped_with_hold = capped_only + "[UI-AUTH] AF0-LIVE HOLD t_ms=5000 phase=1 value=0000\n"
    assert failure_bundle.analyze_dserr(capped_with_hold).status == "unmeasured"

    # Error observed after CAP still fails closed as error.
    capped_with_err = capped_only + "[UI-AUTH] AF0-LIVE HOLD t_ms=5000 phase=1 value=000a\n"
    res_err = failure_bundle.analyze_dserr(capped_with_err)
    assert res_err.status == "error"
    assert res_err.codes == ["000a"]

    # Post-cap exit BYTES confirming 0000 restores clean.
    capped_with_bytes = (
        capped_only
        + "[UI-AUTH] BYTES field=candidate_AF0 address=00000af0 length=2 status=1 domain=1 hex=0000\n"
    )
    assert failure_bundle.analyze_dserr(capped_with_bytes).status == "clean"

    # Snapshot dserrCode reading 0000 also confirms post-cap 0000.
    snap_ok = SimpleNamespace(raw={"dserrCode": {"status": "readable", "valueHex": "0000"}})
    assert failure_bundle.analyze_dserr(capped_only, snapshot=snap_ok).status == "clean"


def test_extract_lease_record_unwraps_identity_even_with_session_verify_lease():
    identity = SimpleNamespace(
        emulator_pid=12345,
        start=1732946400,
        rundir_text="/tmp/ss-slot-1/runs/r1",
        wrapper_pid=12340,
        label="slot-1",
    )
    guard = SimpleNamespace(identity=identity)
    session_ok = SimpleNamespace(lease_guard=guard, verify_lease=lambda: None)
    rec = failure_bundle.extract_lease_record(session=session_ok)
    assert rec == {
        "emu_pid": 12345,
        "start": "1732946400",
        "rundir": "/tmp/ss-slot-1/runs/r1",
        "wrapper_pid": 12340,
        "label": "slot-1",
        "valid": True,
    }

    def _boom():
        raise RuntimeError("lease lost")

    session_bad = SimpleNamespace(lease_guard=guard, check_lease=_boom)
    rec_bad = failure_bundle.extract_lease_record(session=session_bad)
    assert rec_bad["emu_pid"] == 12345
    assert rec_bad["start"] == "1732946400"
    assert rec_bad["rundir"] == "/tmp/ss-slot-1/runs/r1"
    assert rec_bad["valid"] is False


def test_capture_failure_bundle_supports_string_session_log_text(tmp_path):
    class SessionWithStrLog:
        @property
        def log_text(self) -> str:
            return (
                "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=900\n"
                "[UI-AUTH] AF0-LIVE t_ms=100 phase=0 from=0000 to=0000\n"
                "[APP] frontApp='SimpleText' modal=1 win=0x1 title='Save' ticks=950\n"
            )

    bundle = failure_bundle.capture_failure_bundle(
        tmp_path,
        step="str_log_session",
        reason="check string log_text",
        session=SessionWithStrLog(),
    )
    assert bundle.artifacts["log_slice"]["present"] is True
    assert "[APP] frontApp='SimpleText'" in (bundle.bundle_dir / "log_slice.txt").read_text()
    assert bundle.metadata["dserr"] == {"status": "clean", "codes": []}
