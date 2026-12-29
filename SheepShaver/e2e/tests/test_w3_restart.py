"""Both the input driver and the capture client expire at a guest Restart."""

from contextlib import nullcontext
from types import SimpleNamespace

import pytest

import run_sheepstation_w3_qualification as w3


def test_s3_reconnects_before_driving_second_probe(monkeypatch, tmp_path):
    old, new = object(), object()
    mounts = ["[DISK-CLASSIC] MOUNTED "]
    guest = SimpleNamespace(
        lease_identity=SimpleNamespace(run_dir=tmp_path),
        log_text=lambda: "".join(mounts),
        attach_console=lambda: old,
        reconnect_console=lambda: new,
        await_same_pid_restart=lambda **kw: mounts.append(mounts[0]),
        snapshot_transport=None,
        dump_dir=tmp_path,
    )
    monkeypatch.setattr(w3, "GuestSession", lambda *a, **kw: nullcontext(guest))
    monkeypatch.setattr(w3, "verify_live_exact_lease", lambda *a: dict(emu_pid=7, start_token=8))
    monkeypatch.setattr(w3, "copy_slot_run_artifacts", lambda *a: None)
    monkeypatch.setattr(w3, "terminate_bound_lease_if_unclean", lambda *a, **kw: None)
    monkeypatch.setattr(w3.native_nvram, "launch_inputs", lambda mode: None)
    monkeypatch.setattr(w3.qd_suite, "build_accel_testout_disk", lambda *a, **kw: tmp_path / "disk")
    monkeypatch.setattr(w3.qd_suite, "wait_for_desktop_fast_aaud", lambda *a: True)
    monkeypatch.setattr(w3.rpc, "socket_path_from_log", lambda log: "endpoint")
    monkeypatch.setattr(w3.rpc.RpcClient, "connect", lambda *a, **kw: nullcontext())
    monkeypatch.setattr(w3.base, "ensure_guest_mode", lambda *a: None)
    monkeypatch.setattr(w3.mode_matrix, "rpc_display_resize", lambda *a: dict(modeGeneration=len(mounts)))
    monkeypatch.setattr(w3.hilite, "special_item_y", lambda *a: 1)
    monkeypatch.setattr(w3.hilite, "finder_shutdown_select", lambda *a, **kw: None)
    monkeypatch.setattr(w3, "time", SimpleNamespace(time=lambda: 10, sleep=lambda _: None, monotonic=w3.time.monotonic))

    def driver(**kw):
        return SimpleNamespace(console=kw["console"], wait_for=lambda *a, **kw: None)

    monkeypatch.setattr(w3.mode_matrix, "UiDriver", driver)
    seen = []

    def drive(session, ui, console, *args):
        seen.append((ui.console, console))
        if len(mounts) == 2:
            raise RuntimeError("second launch reached")
        return {"done_title": "QD Accel Done"}

    monkeypatch.setattr(w3, "drive_qd_accel_probe_with_journal_flush", drive)
    with pytest.raises(RuntimeError, match="second launch reached"):
        w3._run_s3_restart_accel_leg(
            leg_name="s3", boot_source=tmp_path / "source", guest_vm_mode="on",
            leg_dir=tmp_path, expected_bin={},
        )
    assert seen == [(old, old), (new, new)]


@pytest.mark.parametrize("channel", ["rgb24", "raw32"])
@pytest.mark.parametrize("tag", [*w3.QD_STAGE_ORACLES, "pixel_digest"])
def test_w3_checks_geometry_and_later_pixels_independently(tag, channel):
    stages = {
        "SUITE_8_BOUNDARY_GEOMETRY": ("0xd999066ab988a4e6", "0x8277479055a4708a"),
        "SUITE_9_THRESHOLD_63_64_65": ("0x826374cba378bd82", "0x80d5b79a094fa3b6"),
        "SUITE_10_COLORED_XOR_FALLBACK": ("0x9779774f7ed5c71e", "0xfbfe4e67020b8b72"),
    }
    parsed = {
        "stages": {k: dict(rgb24=r, raw32=b) for k, (r, b) in stages.items()},
        "pixel_digest": dict(rgb24="0x9779774f7ed5c71e", raw32="0xfbfe4e67020b8b72"),
        "odd_stride_digest": dict.fromkeys(("rgb24", "raw32"), w3.EXPECTED_QD_ODD_STRIDE),
        "offscreen_big32_digest": dict.fromkeys(("rgb24", "raw32"), w3.EXPECTED_QD_BIG32),
    }
    w3.assert_bit_exact_qd_oracle(parsed)
    target = parsed["pixel_digest"] if tag == "pixel_digest" else parsed["stages"][tag]
    target[channel] = hex(int(target[channel], 16) ^ 1)
    with pytest.raises(RuntimeError, match="mismatch"):
        w3.assert_bit_exact_qd_oracle(parsed)
