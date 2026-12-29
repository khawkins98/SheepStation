"""The Quake III result must come from the current replay."""

from PIL import Image, ImageDraw

from run_quake3_demo import (
    console_echoed_token, host_console_open, host_swaps, primitive_rejections, replay_swap_timing,
    scene_content_tiles, timing_result,
)


def test_quake3_result_accepts_real_console_punctuation():
    text = "qbench234567\n2115 frames, 24.7 seconds: 85.6 fps\n"
    assert timing_result(text, "qbench234567") == {"frames": 2115, "seconds": 24.7, "fps": 85.6}


def test_quake3_result_ignores_stale_score_and_inconsistent_ocr():
    old_result = "qbench234567\n2115 frames, 24.7 seconds: 85.6 fps\n"
    assert timing_result(old_result + "qbench765432", "qbench765432") is None
    assert timing_result("qbench765432\n2115 frames 24.7 seconds 95.6 fps", "qbench765432") is None


def test_quake3_rejected_draws_are_counted_by_reason():
    log = ("[ATI-PRIM-REJECT] reason=texture-state count=64 fmt=00000087\n"
           "[ATI-PRIM-REJECT] reason=context count=4 fmt=00000087\n"
           "[ATI-PRIM-REJECT] reason=texture-state count=128 fmt=00000087\n")
    assert primitive_rejections(log) == {"texture-state": 128, "context": 4}


def test_quake3_result_accepts_punctuation_from_hosted_console_crop():
    assert timing_result("1346 frames. 94,2 seconds. 14.3 fps", None) == {
        "frames": 1346, "seconds": 94.2, "fps": 14.3,
    }


def test_host_swap_counter_ignores_offscreen_and_rejected_draws():
    log = (
        "[OPENGL-SPIKE] synchronous-window-swap=1 640x480 backend=metal count=64\n"
        "[OPENGL-SPIKE] synchronous-window-swap=0 640x480 backend=metal count=128\n"
        "[OPENGL-SPIKE] synchronous-offscreen-swap=1 128x128 backend=metal count=160\n"
        "[OPENGL-SPIKE] synchronous-window-swap=1 640x480 backend=metal count=96\n"
    )
    assert host_swaps(log) == 96


def test_host_console_requires_the_same_token_on_both_lines():
    ink = Image.new("L", (340, 80))
    token = Image.new("L", (80, 16))
    draw = ImageDraw.Draw(token)
    for x in range(0, 80, 8):
        draw.rectangle((x, 2, x + 3, 10), fill=255)
    assert not console_echoed_token(ink)
    ink.paste(token, (64, 32))
    assert not console_echoed_token(ink)
    ink.paste(token, (8, 48))
    assert console_echoed_token(ink)
    ink.putpixel((8, 48), 255)
    assert not console_echoed_token(ink)

def test_scene_content_excludes_a_black_view_with_a_solid_hud(tmp_path):
    image = Image.new("L", (576, 406))
    draw = ImageDraw.Draw(image)
    draw.rectangle((30, 365, 530, 380), fill=255)
    path = tmp_path / "scene.png"
    image.save(path)
    assert scene_content_tiles(path) == 0

    # Varying brightness spread across the view counts as content.
    for x in range(576):
        draw.line((x, 0, x, 350), fill=32 + x % 96)
    image.save(path)
    assert scene_content_tiles(path) == 12


def test_host_console_requires_the_red_backing_across_the_crop(tmp_path):
    path = tmp_path / "console.png"
    pixels = Image.new("RGB", (340, 80), (41, 33, 73))
    pixels.save(path)
    assert not host_console_open(path)
    draw = ImageDraw.Draw(pixels)
    draw.rectangle((0, 0, 339, 65), fill=(20, 7, 7))
    pixels.save(path)
    assert host_console_open(path)


def test_replay_swap_timing_uses_cumulative_deltas_inside_one_replay():
    log = (
        "[OPENGL-SPIKE] window-timing count=960 swap-us=9000 readback-us=8000\n"
        "[OPENGL-SPIKE] window-timing count=1152 swap-us=11000 readback-us=10000\n"
        "[OPENGL-SPIKE] window-timing count=1504 swap-us=15500 readback-us=13900\n"
        "[OPENGL-SPIKE] window-timing count=2304 swap-us=18000 readback-us=17000\n"
    )
    assert replay_swap_timing(log, before=1000) == {"swaps": 352, "swap_us": 4500, "readback_us": 3900}
    assert replay_swap_timing(log, before=3000) is None


def test_finder_open_app_forwards_focus_desktop_and_settle_restore(monkeypatch):
    from types import SimpleNamespace
    from sse2e import finder, uidump

    recorded = {}

    def fake_open_path(target, path, **kw):
        recorded["target"] = target
        recorded["path"] = path
        recorded["kw"] = kw

    def folder(nonce):
        return uidump.Snapshot({
            "nonce": nonce, "ticks": 42, "frontWindowIndex": 0, "modalActive": False,
            "frontWindowIsDialogRecord": False,
            "menuBar": {"menus": [{"id": 128, "title": "Special", "items": []}]},
            "windows": [{
                "index": 0, "title": "Quake3", "ptr": "0x1234", "visible": True,
                "active": True, "windowClass": "document", "isDialog": False,
                "contentBounds": {"left": 10, "top": 30, "right": 300, "bottom": 200},
                "structBounds": {"left": 10, "top": 10, "right": 300, "bottom": 200},
            }],
        })

    snap_obj = SimpleNamespace(
        foreground_process=SimpleNamespace(named=lambda name: "Quake" in name),
        modal_active=False,
        front_window_is_dialog_record=False,
        windows=[],
    )
    fake_driver = SimpleNamespace(
        session=SimpleNamespace(log_text=lambda: "", is_running=lambda: True),
        dump_dir=None,
        artifacts_dir=None,
        log_fn=lambda: "",
        snapshot_fn=lambda *_a, **_kw: folder("after"),
        snapshot=lambda *_a, **_kw: folder("after"),
        guards_pipeline=None,
        type_text=lambda *_a, **_kw: None,
        key=lambda *_a, **_kw: None,
    )
    monkeypatch.setattr(finder, "open_path", fake_open_path)
    monkeypatch.setattr(finder, "_await_finder_focus", lambda *_a, **_kw: folder("before"))
    monkeypatch.setattr(finder, "_wait_for_snapshot", lambda *_a, **_kw: snap_obj)

    finder.open_app(
        fake_driver,
        "MacQuake3",
        folder_path=("MacOS9", "Quake3"),
        settle_restore=3.5,
        focus_desktop=True,
    )
    assert recorded["path"] == ("MacOS9", "Quake3")
    assert recorded["kw"]["settle_restore"] == 3.5
    assert recorded["kw"]["focus_desktop"] is True


def test_quake3_demo_rage128_passes_settle_restore_and_focus_desktop(tmp_path, monkeypatch):
    from pathlib import Path
    from types import SimpleNamespace
    import run_quake3_demo
    from sse2e import waits

    open_path_calls = []
    dispatch_calls = []
    wait_calls = []

    class FakeGuest:
        def __init__(self, *_a, **_kw):
            self.console_transport = "shm"
            self.lease_identity = SimpleNamespace(
                to_dict=lambda: {},
                rundir_text=str(tmp_path),
                binary="/tmp/SheepShaver",
            )
            self.guard = object()
            self.snapshot_transport = None
            self.dump_dir = tmp_path
            self.runner = SimpleNamespace(copy_artifacts=lambda _dst: None)

        def __enter__(self):
            return self

        def __exit__(self, *_a):
            return False

        def log_text(self):
            return "PREFIX[APP] frontApp='MacQuake3' modal=0 win=0x0 title='' ticks=10\n[ATI-MODE] live\n"

        def attach_console(self):
            return object()

        def shutdown(self, timeout=60):
            return {"powerdown": True, "exit_code": 0, "timeout": timeout}

    class FakeDriver:
        def __init__(self, *_a, **_kw):
            pass

        def wait_for(self, *_a, **_kw):
            return None

    monkeypatch.setattr(run_quake3_demo, "GuestSession", FakeGuest)
    monkeypatch.setattr(run_quake3_demo, "UiDriver", FakeDriver)
    monkeypatch.setattr(run_quake3_demo, "wait_for_desktop_or_aaud", lambda *_a, **_kw: True)
    monkeypatch.setattr(run_quake3_demo, "_verify_live_exact_lease", lambda *_a, **_kw: {})
    monkeypatch.setattr(run_quake3_demo, "file_sha256", lambda *_a, **_kw: "sha")
    monkeypatch.setattr(run_quake3_demo, "_binary_build_id", lambda *_a, **_kw: "build-id")
    monkeypatch.setattr(run_quake3_demo.observe, "saw_clean_shutdown", lambda _log: True)
    monkeypatch.setattr(run_quake3_demo, "run_timedemo", lambda *_a, **_kw: [{"frames": 2115, "fps": 30.0}])
    monkeypatch.setattr(run_quake3_demo, "_terminate_bound_lease_if_unclean", lambda *_a, **_kw: None)
    monkeypatch.setattr(run_quake3_demo.time, "sleep", lambda _s: None)
    monkeypatch.setattr(
        run_quake3_demo.finder,
        "open_path",
        lambda driver, path, **kw: open_path_calls.append((path, kw)),
    )
    monkeypatch.setattr(
        run_quake3_demo.finder,
        "dispatch_open",
        lambda driver, app, **kw: (dispatch_calls.append((app, kw)), 6)[1],
    )
    monkeypatch.setattr(
        run_quake3_demo,
        "wait_rage128_launch",
        lambda log_fn, app, deadline: wait_calls.append((log_fn(), app)),
    )
    monkeypatch.setattr(
        run_quake3_demo.failure_bundle,
        "analyze_dserr",
        lambda _log: SimpleNamespace(status="clean", to_dict=lambda: {"status": "clean"}),
    )
    (tmp_path / "boot.log").write_text(
        "[SYSV] osVersion=0x0922\nShutdown complete.\n[ATI-PRIM-SINK] accepted=100\n",
        encoding="utf-8",
    )

    args = SimpleNamespace(
        system=Path("/tmp/system.dsk"),
        native_nvram="off",
        guest_vm="off",
        renderer="rage128",
        display="rage128",
        console_transport="shm",
        benchmark=False,
        runs=1,
        demo_timeout=60.0,
        volume="MacOS9",
        folder=["Quake3"],
        app="MacQuake3",
    )
    report = {"profile": "newworld-ati-cursor-v0228"}
    rc = run_quake3_demo.run(args, tmp_path, report)
    assert rc == 0
    assert len(open_path_calls) == 1
    assert open_path_calls[0][0] == ("MacOS9", "Quake3")
    assert open_path_calls[0][1]["settle_restore"] == waits.DEFAULT_RESTORE_SETTLE_S
    assert open_path_calls[0][1]["focus_desktop"] is True
    assert len(dispatch_calls) == 1
    assert dispatch_calls[0][0] == "MacQuake3"
    assert dispatch_calls[0][1]["parent_title"] == "Quake3"
    assert len(wait_calls) == 1
    assert wait_calls[0][1] == "MacQuake3"
    assert wait_calls[0][0].startswith("[APP]")


def test_wait_rage128_launch_succeeds_fails_fast_and_times_out(monkeypatch):
    from types import SimpleNamespace
    import pytest
    import run_quake3_demo

    monkeypatch.setattr(run_quake3_demo.time, "sleep", lambda _s: None)
    monkeypatch.setattr(
        run_quake3_demo.failure_bundle,
        "analyze_dserr",
        lambda log: SimpleNamespace(status="error" if "DSERR_BAD" in log else "clean"),
    )

    # Succeeds once both [APP] matching app_name and [ATI-MODE]/[ATI-TEX-SAMPLE] appear.
    logs = iter([
        "[APP] frontApp='Finder' modal=0 win=0x1 title='Quake 3 Demo' ticks=10\n",
        "[APP] frontApp='MacQuake3' modal=0 win=0x0 title='' ticks=20\n",
        "[APP] frontApp='MacQuake3' modal=0 win=0x0 title='' ticks=20\n[ATI-MODE] live PixMap\n",
    ])
    run_quake3_demo.wait_rage128_launch(lambda: next(logs), "MacQuake3", run_quake3_demo.time.monotonic() + 5)

    # Fails fast on guest crash or DSErr.
    with pytest.raises(RuntimeError, match="guest crash or system error"):
        run_quake3_demo.wait_rage128_launch(
            lambda: "DSERR_BAD\n",
            "MacQuake3",
            run_quake3_demo.time.monotonic() + 5,
        )

    # Times out when the ATI launch witness never arrives.
    with pytest.raises(RuntimeError, match="timed out"):
        run_quake3_demo.wait_rage128_launch(
            lambda: "[APP] frontApp='Finder' modal=0 win=0x1 title='Quake 3 Demo' ticks=10\n",
            "MacQuake3",
            run_quake3_demo.time.monotonic() - 1,
        )
