"""Offline unit tests for live/offline developer inspection CLI (sse2e.inspect_ui)."""
from __future__ import annotations

import ast
import json
from pathlib import Path

from PIL import Image, ImageChops
from pyflakes import api as pyflakes_api
from pyflakes.reporter import Reporter

import inspect_ui as inspect_cli
from sse2e import inspect_ui, session, uidump

E2E_DIR = Path(__file__).resolve().parents[1]


def _rich_snapshot_dict(*, width: int = 640, height: int = 480) -> dict:
    return {
        "schemaVersion": 1,
        "backend": "A",
        "nonce": "abc12345",
        "ticks": 4242,
        "sysVersion": "0x0922",
        "screen": {"width": width, "height": height, "depth": 32},
        "modalActive": True,
        "frontWindowIsDialogRecord": True,
        "frontWindowIndex": 0,
        "menuBar": {
            "height": 20,
            "lastRight": 195,
            "menus": [
                {
                    "id": 128,
                    "menuLeft": 6,
                    "menuWidth": 120,
                    "menuHeight": 180,
                    "menuTitleRight": 30,
                    "enabled": True,
                    "role": "apple",
                    "title": "\uf8ff",
                    "items": [
                        {"index": 1, "enabled": True, "text": "About This Computer"},
                    ],
                },
                {
                    "id": 129,
                    "menuLeft": 30,
                    "menuWidth": 140,
                    "menuHeight": 200,
                    "menuTitleRight": 68,
                    "enabled": True,
                    "title": "File",
                    "items": [
                        {"index": 1, "enabled": True, "text": "Open", "cmdKey": "O"},
                        {"index": 2, "enabled": True, "text": "Label", "submenu": 200},
                        {"index": 3, "enabled": False, "text": "Print"},
                    ],
                },
                {
                    "id": 130,
                    "menuLeft": 68,
                    "menuWidth": 130,
                    "menuHeight": 160,
                    "enabled": False,
                    "title": "Edit",
                    "items": [
                        {"index": 1, "enabled": False, "text": "Undo", "cmdKey": "Z"},
                    ],
                },
            ],
            "submenus": [
                {
                    "id": 200,
                    "menuWidth": 110,
                    "menuHeight": 90,
                    "enabled": True,
                    "title": "Label",
                    "items": [
                        {"index": 1, "enabled": True, "text": "Essential"},
                        {"index": 2, "enabled": True, "text": "Hot"},
                    ],
                }
            ],
        },
        "windows": [
            {
                "index": 0,
                "title": "Save As",
                "windowClass": "dialog",
                "dialogKind": "NavPutFile",
                "isDialog": True,
                "active": True,
                "visible": True,
                "collapsed": False,
                "contentBounds": {"left": 100, "top": 80, "right": 520, "bottom": 360},
                "structBounds": {"left": 96, "top": 60, "right": 524, "bottom": 364},
                "items": [
                    {
                        "index": 1,
                        "type": "button",
                        "text": "Save",
                        "default": True,
                        "enabled": True,
                        "actionable": True,
                        "hidden": False,
                        "rect": {"left": 420, "top": 315, "right": 495, "bottom": 340},
                    },
                    {
                        "index": 2,
                        "type": "button",
                        "text": "Eject",
                        "enabled": False,
                        "hilite": 255,
                        "actionable": False,
                        "hidden": False,
                        "rect": {"left": 330, "top": 315, "right": 405, "bottom": 340},
                    },
                    {
                        "index": 3,
                        "type": "button",
                        "text": "HiddenBtn",
                        "enabled": True,
                        "actionable": False,
                        "hidden": True,
                        "rect": {"left": 120, "top": 315, "right": 210, "bottom": 340},
                    },
                    {
                        "index": 4,
                        "type": "staticText",
                        "text": "Save document as:",
                        "enabled": True,
                        "rect": {"left": 120, "top": 110, "right": 280, "bottom": 130},
                    },
                ],
            },
            {
                "index": 1,
                "title": "Untitled",
                "windowClass": "document",
                "isDialog": False,
                "active": False,
                "visible": True,
                "collapsed": False,
                "contentBounds": {"left": 30, "top": 40, "right": 340, "bottom": 280},
                "structBounds": {"left": 30, "top": 22, "right": 340, "bottom": 280},
                "items": [],
            },
        ],
    }


def test_offline_cli_renders_dump_menus_and_annotated_png(tmp_path, capsys):
    snap_path = tmp_path / "snapshot.json"
    shot_path = tmp_path / "screen.png"
    out_path = tmp_path / "out" / "annotated.png"

    snap_dict = _rich_snapshot_dict()
    snap_path.write_text(json.dumps(snap_dict), encoding="utf-8")
    Image.new("RGB", (640, 480), (210, 210, 210)).save(shot_path)

    rc = inspect_cli.main([
        "--snapshot-json", str(snap_path),
        "--screenshot", str(shot_path),
        "--out", str(out_path),
    ])
    assert rc == 0

    stdout = capsys.readouterr().out
    assert "Screen 640x480" in stdout
    assert "'Save As'" in stdout
    assert "dialogKind=NavPutFile" in stdout
    assert "MenuBar height=20 lastRight=195 menus=3 submenus=1" in stdout
    assert "Menu[129] 'File' x=(30..68)" in stdout
    # Rightmost menu falls back to lastRight=195 when menuTitleRight is omitted.
    assert "Menu[130] 'Edit' x=(68..195)" in stdout
    assert "Submenus (1):" in stdout
    assert "Submenu[200] 'Label'" in stdout
    assert "-> submenu=200" in stdout

    assert out_path.is_file()
    with Image.open(shot_path) as orig, Image.open(out_path) as ann:
        assert ann.size == (640, 480)
        assert ann.mode == "RGB"
        diff = ImageChops.difference(orig, ann)
        assert diff.getbbox() is not None


def test_annotate_screenshot_distinguishes_item_states_and_scales_menubar(tmp_path):
    snap = uidump.Snapshot(_rich_snapshot_dict(width=640, height=480))
    # Simulate 800x600 host canvas over 640x480 guest coordinates.
    canvas = Image.new("RGB", (800, 600), (200, 200, 200))
    annotated, summary = inspect_ui.annotate_screenshot(
        canvas, snap, tmp_path / "scaled.png"
    )

    assert annotated.size == (800, 600)
    assert summary.windows_drawn == 2
    assert summary.items_actionable == 1
    assert summary.items_disabled == 1
    assert summary.items_hidden == 1
    assert summary.items_other == 1
    assert summary.menus_drawn == 3
    assert summary.submenus_count == 1
    assert [(b.title, b.left, b.right) for b in summary.menu_bounds] == [
        ("\uf8ff", 6, 30),
        ("File", 30, 68),
        ("Edit", 68, 195),
    ]
    assert any("dialogKind=NavPutFile" in lbl for lbl in summary.window_labels)
    assert any("(actionable)" in lbl for lbl in summary.item_labels)
    assert any("(disabled)" in lbl for lbl in summary.item_labels)
    assert any("(hidden)" in lbl for lbl in summary.item_labels)


def test_resolve_menu_title_bounds_supports_menu_attributes_and_next_left_fallback():
    snap = uidump.Snapshot({
        "backend": "A",
        "windows": [],
        "menuBar": {
            "height": 20,
            "lastRight": 140,
            "menus": [
                {"id": 1, "menuLeft": 10, "title": "File", "items": []},
                {"id": 2, "menuLeft": 55, "title": "Edit", "items": []},
            ],
        },
    })
    bar_h, last_right, bounds = inspect_ui.resolve_menu_title_bounds(snap)
    assert bar_h == 20
    assert last_right == 140
    assert [(b.left, b.right) for b in bounds] == [(10, 55), (55, 140)]

    # Also verify MenuBar/Menu attribute fallback when raw menuBar is absent.
    setattr(snap.menu_bar, "last_right", 140)
    setattr(snap.menu_bar.menus[1], "title_right", 132)
    snap.raw.pop("menuBar")
    _, last_right2, bounds2 = inspect_ui.resolve_menu_title_bounds(snap)
    assert last_right2 == 140
    assert [(b.left, b.right) for b in bounds2] == [(10, 55), (55, 132)]


def test_live_rpc_and_slot_attachment_are_strictly_read_only(tmp_path, capsys, monkeypatch):
    slot_dir = tmp_path / "slot3"
    run_dir = slot_dir / "runs" / "r1"
    run_dir.mkdir(parents=True)
    sock_path = tmp_path / "rpc.sock"
    sock_path.write_text("", encoding="utf-8")

    (slot_dir / "lease").write_text(f"rundir={run_dir}\n", encoding="utf-8")
    (run_dir / "boot.log").write_text(
        f"[BOOT] starting\n[RPC] C2.0 server listening at {sock_path}\n",
        encoding="utf-8",
    )
    (run_dir / "prefs").write_text("vncport 5903\n", encoding="utf-8")

    rpc_calls: list[tuple[str, int]] = []
    vnc_calls: list[tuple[str, object]] = []

    from types import SimpleNamespace
    owner = SimpleNamespace(emulator_pid=123, run_dir=run_dir)
    monkeypatch.setattr(inspect_ui, "_live_slot", lambda _: owner)

    class FakeRpcClient:
        def peer_pid(self):
            return 123

        def invoke_get_string(self, method_id: int) -> str:
            rpc_calls.append(("invoke_get_string", method_id))
            return json.dumps(_rich_snapshot_dict())

        def invoke_int32(self, *_args):
            raise AssertionError("inspect_ui must never invoke mutating RPC methods")

        def close(self) -> None:
            rpc_calls.append(("close", 0))

    class FakeVnc:
        def __init__(self, *, host: str = "127.0.0.1", port: int = 5950):
            vnc_calls.append(("init", (host, port)))

        def capture(self, path: str) -> None:
            vnc_calls.append(("capture", path))
            Image.new("RGB", (640, 480), (180, 190, 200)).save(path)

        def click(self, *_a, **_k):
            raise AssertionError("inspect_ui must never inject VNC clicks")

        def key(self, *_a, **_k):
            raise AssertionError("inspect_ui must never inject VNC keys")

        def close(self) -> None:
            vnc_calls.append(("close", None))

    out_png = tmp_path / "live_overlay.png"
    rc = inspect_ui.main(
        ["--slot", str(slot_dir), "--vnc-port", "5903", "--out", str(out_png)],
        rpc_connect=lambda path, _t: FakeRpcClient(),
        vnc_factory=FakeVnc,
    )
    assert rc == 0
    assert rpc_calls == [("invoke_get_string", session.METHOD_UI_SNAPSHOT), ("close", 0)]
    assert vnc_calls[0] == ("init", ("127.0.0.1", 5903))
    assert vnc_calls[1][0] == "capture"
    assert vnc_calls[2] == ("close", None)
    assert out_png.is_file()
    assert "MenuBar height=20 lastRight=195" in capsys.readouterr().out

    # A lease rollover while capturing cannot publish the overlay, including
    # when an earlier run left a valid file at the requested destination.
    out_png.write_bytes(b"previous")
    owners = iter([owner, SimpleNamespace(emulator_pid=321, run_dir=run_dir)])
    monkeypatch.setattr(inspect_ui, "_live_slot", lambda _: next(owners))
    assert inspect_ui.main(
        ["--slot", str(slot_dir), "--vnc-port", "5903", "--out", str(out_png)],
        rpc_connect=lambda *_: FakeRpcClient(), vnc_factory=FakeVnc,
    ) == 1
    assert "lease changed" in capsys.readouterr().err
    assert out_png.read_bytes() == b"previous"

    monkeypatch.setattr(inspect_ui, "_live_slot", lambda _: owner)
    owner.emulator_pid = 321
    assert inspect_ui.main(["--slot", str(slot_dir)], rpc_connect=lambda *_: FakeRpcClient()) == 1
    assert "RPC peer differs" in capsys.readouterr().err

    # Direct --rpc flag also works cleanly.
    rpc_calls.clear()
    rc_direct = inspect_ui.main(
        ["--rpc", str(sock_path)],
        rpc_connect=lambda _p, _t: FakeRpcClient(),
    )
    assert rc_direct == 0
    assert rpc_calls == [("invoke_get_string", 17), ("close", 0)]


def test_slot_fallback_to_dump_dir_and_cli_error_paths(tmp_path, capsys):
    # Slot with NS_UI_DUMP_DIR in launch and no RPC socket.
    run_dir = tmp_path / "run_dump"
    dump_dir = tmp_path / "dump"
    run_dir.mkdir()
    dump_dir.mkdir()
    (run_dir / "launch").write_text(f"env=FOO=1 NS_UI_DUMP_DIR={dump_dir}\n", encoding="utf-8")

    # Pre-populate ns_ui.A.json and ns_ui.done via monkeypatch-free poll?
    # FilePollSnapshotTransport unlinks ns_ui.done before writing ns_ui.req, so
    # write ns_ui.done/ns_ui.A.json when FilePollSnapshotTransport is invoked via dump-dir.
    orig_snapshot = session.FilePollSnapshotTransport.snapshot
    try:
        def _fake_poll(self, timeout=5.0):
            assert self.dump_dir == dump_dir
            return uidump.Snapshot(_rich_snapshot_dict())

        session.FilePollSnapshotTransport.snapshot = _fake_poll  # type: ignore[method-assign]
        rc = inspect_ui.main(["--slot", str(run_dir)])
        assert rc == 0
        assert "Screen 640x480" in capsys.readouterr().out
    finally:
        session.FilePollSnapshotTransport.snapshot = orig_snapshot  # type: ignore[method-assign]

    # Missing source argument -> exit 2
    assert inspect_ui.main([]) == 2
    # --out without --screenshot or live VNC port -> exit 2
    snap_path = tmp_path / "snap.json"
    snap_path.write_text(json.dumps(_rich_snapshot_dict()), encoding="utf-8")
    assert inspect_ui.main(["--snapshot-json", str(snap_path), "--out", str(tmp_path / "x.png")]) == 2
    # Missing JSON file -> exit 1
    assert inspect_ui.main(["--snapshot-json", str(tmp_path / "nope.json")]) == 1


def test_inspect_ui_respects_layering_ocr_policy_and_pyflakes():
    inspect_pkg_path = E2E_DIR / "sse2e" / "inspect_ui.py"
    inspect_cli_path = E2E_DIR / "inspect_ui.py"
    for path in (inspect_pkg_path, inspect_cli_path):
        src = path.read_text(encoding="utf-8")
        assert "tesseract" not in src
        tree = ast.parse(src)
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                for alias in node.names:
                    assert not alias.name.startswith("run_")
            elif isinstance(node, ast.ImportFrom):
                mod = node.module or ""
                assert not mod.startswith("run_")
                for alias in node.names:
                    assert alias.name != "journey"

    class _Collector(Reporter):
        def __init__(self) -> None:
            self.issues: list[str] = []

        def unexpectedError(self, filename, msg):
            self.issues.append(f"{filename}: {msg}")

        def syntaxError(self, filename, msg, lineno, offset, text):
            self.issues.append(f"{filename}:{lineno}: {msg}")

        def flake(self, message):
            self.issues.append(str(message))

    collector = _Collector()
    for target in (inspect_pkg_path, inspect_cli_path, Path(__file__)):
        pyflakes_api.checkPath(str(target), collector)
    assert collector.issues == []


def test_resolve_menu_title_bounds_repairs_inverted_app_menu_and_sanitizes_control_chars(tmp_path):
    raw = {
        "backend": "A",
        "screen": {"width": 640, "height": 480, "depth": 32},
        "windows": [],
        "menuBar": {
            "height": 20,
            "lastRight": 451,
            "menus": [
                {
                    "id": 128,
                    "menuLeft": 10,
                    "menuTitleRight": 38,
                    "title": "\uf8ff",
                    "enabled": True,
                    "role": "apple",
                    "items": [{"index": 1, "enabled": True, "text": "\x00\x00AirPort"}],
                },
                {"id": -16490, "menuLeft": 410, "menuTitleRight": 542, "title": "Help", "enabled": True, "items": []},
                {"id": -16489, "menuLeft": 542, "menuTitleRight": 451, "title": "\x01\x0eAudion\x7f", "enabled": True, "items": []},
            ],
        },
    }
    snap = uidump.Snapshot(raw)
    _bh, _lr, bounds = inspect_ui.resolve_menu_title_bounds(snap)
    assert [(b.left, b.right) for b in bounds] == [(10, 38), (410, 542), (542, 640)]

    summary_text = inspect_ui.format_menu_bar_summary(snap)
    assert "Apple" in summary_text
    assert "'AirPort'" in summary_text
    assert "'Audion'" in summary_text
    assert "\x00" not in summary_text and "\x01" not in summary_text and "\x7f" not in summary_text

    # When screen.width is omitted, inverted menuTitleRight falls back to None rather than left > right.
    no_screen = uidump.Snapshot({k: v for k, v in raw.items() if k != "screen"})
    _bh2, _lr2, bounds2 = inspect_ui.resolve_menu_title_bounds(no_screen)
    assert bounds2[-1].left == 542 and bounds2[-1].right is None

    png = tmp_path / "shot.png"
    Image.new("RGB", (640, 480), (200, 200, 200)).save(png)
    _annotated, summary = inspect_ui.annotate_screenshot(png, snap)
    assert summary.menus_drawn == 3


def test_json_separates_focus_availability_and_disabled(tmp_path, capsys):
    raw = _rich_snapshot_dict()
    item = raw["windows"][0]["items"][0]
    item.update(type="editText", liveState="live", live={"source": "TERecord", "focused": True})
    path = tmp_path / "input.json"
    path.write_text(json.dumps(raw))
    assert inspect_ui.main(["--snapshot-json", str(path), "--json"]) == 0
    data = json.loads(capsys.readouterr().out)
    assert data["front_window"]["title"] == "Save As"
    assert data["focused_item"] == 1
    assert data["front_app"] is None
    assert data["snapshot"]["menuBar"]["menus"][1]["items"][2]["enabled"] is False
    assert data["selection"]["status"] == "unavailable"
    raw.pop("menuBar")
    raw["frontWindowIndex"] = 1
    partial = inspect_ui.inspection_record(uidump.Snapshot(raw))
    assert partial["focused_item"] is None and partial["menus_status"] == "unavailable"
    assert inspect_ui.main(["--snapshot-json", str(path), "--selection"]) == 1


def test_native_overlay_is_bound_and_optional_query_runs_last(tmp_path, monkeypatch):
    from dataclasses import dataclass
    from types import SimpleNamespace
    import pytest
    from sse2e import rpc

    calls = []
    binding = SimpleNamespace(generation=7, canvas_size=(640, 480))

    @dataclass
    class Reply:
        status: str = "partial"
        trust: str = "guest-cooperative"

    class Client:
        def peer_pid(self):
            return 987

        def invoke_get_string(self, method_id):
            assert method_id == 17
            calls.append("snapshot")
            return json.dumps(_rich_snapshot_dict())

        def guest_agent_get_finder_selection(self):
            calls.append("query")
            return Reply()

    class Console:
        denied = False

        def session_binding(self):
            return binding

        def capture(self, path, *, expected_binding=None):
            if self.denied:
                raise rpc.RpcError("refused")
            calls.append("frame")
            if len(calls) == 3:
                assert expected_binding is binding
            Image.new("RGB", binding.canvas_size).save(path)

        def close(self):
            calls.append("close")

    def attach(client, *, timeout, expected_peer_pid):
        assert expected_peer_pid == 987
        return Console()

    monkeypatch.setattr(session, "attach_console", attach)
    image = tmp_path / "native.png"
    data = inspect_ui.inspect_rpc(Client(), out=image, selection=True)
    assert image.is_file() and data["frame"]["generation"] == 7
    assert calls == ["frame", "snapshot", "frame", "close", "query"]
    assert data["selection"]["status"] == "partial"
    assert data["confidence"] == "mixed"
    for evidence in (data, json.loads(json.dumps(data)), data["selection"]):
        with pytest.raises(rpc.RpcRefusalError, match="cooperative"):
            rpc.require_host_observed_verdict(evidence)
    assert data["selection"]["read_at_ns"] >= data["frame"]["read_at_ns"]
    image.unlink()
    calls.clear()
    binding.canvas_size = (800, 600)
    with pytest.raises(inspect_ui.InspectError, match="geometry"):
        inspect_ui.inspect_rpc(Client(), out=image)
    Console.denied = True
    with pytest.raises(inspect_ui.InspectError, match="console owner"):
        inspect_ui.inspect_rpc(Client(), out=image)
    assert not image.exists() and "query" not in calls


def test_explicit_foreground_checks_nonce_and_unavailable_agent():
    from sse2e import rpc
    from test_uidump_foreground import reply

    class Client:
        stale = False

        def ui_snapshot(self, nonce, **options):
            assert options["ownership"] == "foreground-v1"
            return reply("wrong" if self.stale else nonce)

        def guest_agent_get_finder_selection(self):
            assert not self.stale, "must not query Finder after refused ownership"
            raise rpc.RpcRefusalError("unavailable")

    client = Client()
    data = inspect_ui.inspect_rpc(client, foreground=True, selection=True)
    assert data["front_app"] == "Finder"
    assert data["selection"]["items"] is None
    client.stale = True
    data = inspect_ui.inspect_rpc(client, foreground=True, selection=True)
    assert data["selection"]["status"] == "unavailable"
    assert "skipped" in data["selection"]["detail"]
    assert data["front_app"] is None and data["confidence"] == "unqualified"
