"""Offline unit tests for ``run_audion_workload.py`` (#3536)."""
from __future__ import annotations

import ast
import json
from pathlib import Path
from types import SimpleNamespace
from typing import Any
import wave

import pytest
from PIL import Image, ImageDraw
from pyflakes import api as pyflakes_api
from pyflakes.reporter import Reporter

import run_audion_workload as audion
from sse2e import guards, journey, session as session_mod, uidump

E2E_DIR = Path(__file__).resolve().parents[1]


class _FakeClock:
    def __init__(self, start: float = 0.0) -> None:
        self.now = start

    def __call__(self) -> float:
        return self.now

    def sleep(self, seconds: float) -> None:
        self.now += max(0.0, seconds)


def _owner(name: str):
    type_hex = "464e4452" if name == "Finder" else "4150504c"
    sig_hex = "4d414353" if name == "Finder" else "4175646e"
    return SimpleNamespace(
        named=lambda expected: expected == name,
        psn=(0, 100 if name == "Finder" else 200),
        name_hex=name.encode("mac_roman").hex(),
        type_hex=type_hex,
        signature_hex=sig_hex,
    )


def _menu_bar(menus_list: list[dict[str, Any]], *, submenus: list[dict[str, Any]] | None = None) -> dict[str, Any]:
    return {
        "height": 20,
        "lastRight": 450,
        "menus": menus_list,
        "submenus": submenus or [],
    }


def _audion_menus(
    *,
    encode_enabled: bool = True,
    open_enabled: bool = True,
    play_enabled: bool = True,
    stop_enabled: bool = False,
) -> dict[str, Any]:
    return _menu_bar(
        [
            {"id": 128, "title": "\uf8ff", "enabled": True, "menuLeft": 10, "menuTitleRight": 38, "role": "apple", "items": []},
            {
                "id": 129,
                "title": "File",
                "enabled": True,
                "menuLeft": 38,
                "menuTitleRight": 74,
                "menuWidth": 130,
                "menuHeight": 63,
                "items": [
                    {"index": 1, "text": "Open…", "enabled": open_enabled},
                    {"index": 2, "text": "Close", "enabled": True},
                    {"index": 3, "text": "Quit", "enabled": True},
                ],
            },
            {
                "id": 131,
                "title": "Control",
                "enabled": True,
                "menuLeft": 74,
                "menuTitleRight": 130,
                "menuWidth": 130,
                "menuHeight": 43,
                "items": [
                    {"index": 1, "text": "Play", "enabled": play_enabled},
                    {"index": 2, "text": "Stop", "enabled": stop_enabled},
                ],
            },
            {
                "id": 133,
                "title": "Tools",
                "enabled": True,
                "menuLeft": 130,
                "menuTitleRight": 184,
                "menuWidth": 180,
                "menuHeight": 43,
                "items": [
                    {"index": 1, "text": "Console", "enabled": True, "submenu": 200},
                    {"index": 2, "text": "Encode Item...", "enabled": encode_enabled},
                ],
            },
        ],
        submenus=[
            {
                "id": 200,
                "title": "Console",
                "enabled": True,
                "menuWidth": 130,
                "menuHeight": 40,
                "items": [{"index": 1, "text": "Encoders…", "enabled": True}],
            }
        ],
    )


def _finder_menus() -> dict[str, Any]:
    return _menu_bar(
        [
            {"id": 1, "title": "File", "enabled": True, "items": []},
            {"id": 2, "title": "Special", "enabled": True, "items": []},
        ]
    )


def _snap(
    windows: list[dict[str, Any]],
    *,
    owner_name: str = "Audion 3",
    menu_bar: dict[str, Any] | None = None,
    modal: bool = False,
    front_dialog_record: bool = False,
    nonce: str = "n1",
    ticks: int = 100,
) -> uidump.Snapshot:
    snap = uidump.Snapshot(
        {
            "backend": "A",
            "nonce": nonce,
            "ticks": ticks,
            "screen": {"width": 640, "height": 480, "depth": 32},
            "modalActive": modal,
            "frontWindowIsDialogRecord": front_dialog_record,
            "frontWindowIndex": 0,
            "windows": windows,
            "menuBar": menu_bar if menu_bar is not None else (_finder_menus() if owner_name == "Finder" else _audion_menus()),
            "dserrCode": {"status": "readable", "valueHex": "0000"},
        }
    )
    snap.foreground_process = _owner(owner_name)
    return snap


def _win(
    title: str,
    *,
    index: int = 0,
    ptr: str = "0xw",
    window_class: str = "document",
    is_dialog: bool = False,
    role: str | None = None,
    bounds: tuple[int, int, int, int] = (20, 40, 420, 320),
    items: list[dict[str, Any]] | None = None,
) -> dict[str, Any]:
    l, t, r, b = bounds
    d: dict[str, Any] = {
        "index": index,
        "ptr": ptr,
        "title": title,
        "windowClass": window_class,
        "isDialog": is_dialog,
        "active": index == 0,
        "visible": True,
        "collapsed": False,
        "suspect": False,
        "contentBounds": {"left": l, "top": t, "right": r, "bottom": b},
        "structBounds": {"left": l, "top": t, "right": r, "bottom": b},
        "items": items or [],
    }
    if role is not None:
        d["role"] = role
    return d


def _dialog_win(
    title: str,
    *,
    ptr: str = "0xdlg",
    buttons: tuple[str, ...] = ("OK",),
    static_texts: tuple[str, ...] = (),
    open_enabled: bool = True,
    desktop_enabled: bool = True,
    with_edit: bool = False,
) -> dict[str, Any]:
    items: list[dict[str, Any]] = []
    idx = 1
    for idx_b, bname in enumerate(buttons):
        enabled_flag = True
        actionable = True
        if bname == "Open":
            actionable = open_enabled
        elif bname == "Desktop":
            actionable = desktop_enabled
        items.append(
            {
                "index": idx,
                "type": "button",
                "text": bname,
                "default": idx_b == 0,
                "enabled": enabled_flag,
                "hilite": 0 if actionable else 255,
                "actionable": actionable,
                "hidden": False,
                "onScreen": True,
                "rect": {"left": 380, "top": 220 + idx_b * 30, "right": 460, "bottom": 240 + idx_b * 30},
            }
        )
        idx += 1
    for txt in static_texts:
        items.append(
            {
                "index": idx,
                "type": "staticText",
                "text": txt,
                "enabled": False,
                "rect": {"left": 150, "top": 190, "right": 450, "bottom": 215},
            }
        )
        idx += 1
    if with_edit:
        items.append(
            {
                "index": idx,
                "type": "editText",
                "text": "untitled",
                "enabled": True,
                "liveState": "live",
                "live": {"source": "TERecord", "text": "untitled", "focused": True, "length": 8, "complete": True},
                "rect": {"left": 160, "top": 340, "right": 360, "bottom": 358},
            }
        )
    return _win(
        title,
        ptr=ptr,
        window_class="dialog",
        is_dialog=True,
        bounds=(140, 180, 480, 380),
        items=items,
    )


def _draw_boxed_menu(img: Image.Image, box: tuple[int, int, int, int], labels: list[str]) -> None:
    draw = ImageDraw.Draw(img)
    l, t, r, b = box
    draw.rectangle([l, t, r - 1, b - 1], fill=(221, 221, 221), outline=(0, 0, 0))
    y = t + 5
    for _lbl in labels:
        for gx in range(l + 18, r - 20, 4):
            draw.line([(gx, y + 2), (gx, y + 11)], fill=(0, 0, 0), width=2)
        y += 18


class _FakeMenuVnc:
    def __init__(self, *, menu_renderer=None, submenu_renderer=None) -> None:
        self.events: list[tuple[Any, ...]] = []
        self._client = SimpleNamespace(protocol=SimpleNamespace(width=640, height=480))
        self._guest_geometry = (640, 480)
        self.menu_renderer = menu_renderer
        self.submenu_renderer = submenu_renderer

    def set_guest_geometry(self, w: int | None, h: int | None) -> None:
        self._guest_geometry = (w, h) if w and h else None

    def key(self, name: str) -> None:
        self.events.append(("key", name))

    def type_text(self, text: str, delay: float = 0.0) -> None:
        self.events.append(("type", text, delay))

    def click(self, x: int, y: int, settle: float = 0.2) -> None:
        self.events.append(("click", x, y))

    def capture(self, path: str) -> None:
        Image.new("RGB", (640, 480), (200, 200, 200)).save(path)

    def held_menu_review_select(self, origin_x: int, origin_y: int, path: str, review, *, settle: float = 1.5):
        img = Image.new("RGB", (640, 480), (204, 204, 220))
        if self.menu_renderer is not None:
            self.menu_renderer(img, origin_x, origin_y)
        img.save(path)
        bounds = review(path)
        self.events.append(("held_menu", origin_x, origin_y, bounds))
        return bounds

    def open_menu_and_capture(self, menu_x: int, path: str, *, menu_y: int = 10, settle: float = 1.5) -> None:
        img = Image.new("RGB", (640, 480), (204, 204, 220))
        if self.menu_renderer is not None:
            self.menu_renderer(img, menu_x, menu_y)
        img.save(path)
        self.events.append(("open_menu_capture", menu_x, menu_y))

    def open_submenu_and_capture(self, menu_x: int, item_x: int, item_y: int, path: str, *, menu_y: int = 10, settle: float = 1.5) -> None:
        img = Image.new("RGB", (640, 480), (204, 204, 220))
        if self.submenu_renderer is not None:
            self.submenu_renderer(img, menu_x, item_x, item_y)
        img.save(path)
        self.events.append(("open_submenu_capture", menu_x, item_x, item_y))

    def submenu_select(self, menu_x: int, parent_x: int, parent_y: int, item_x: int, item_y: int, *, menu_y: int = 10, settle: float = 1.0) -> None:
        self.events.append(("submenu_select", menu_x, parent_x, parent_y, item_x, item_y))


class _ScriptedDriver:
    def __init__(self, snaps: list[uidump.Snapshot], *, vnc: _FakeMenuVnc, clock: _FakeClock, artifacts_dir: Path, log_fn=None) -> None:
        self._snaps = list(snaps)
        self.vnc = vnc
        self.session = None
        self._explicit_transport = self
        self._clock = clock
        self._sleep = clock.sleep
        self._log_fn = log_fn or (lambda: "[UI-AUTH] AF0-LIVE t_ms=10 phase=0 from=0000 to=0000\n")
        self.artifacts_dir = artifacts_dir
        self.capture_bundle_on_failure = True

    def verify_lease(self, *, require_live: bool = True) -> None:
        del require_live

    def snapshot(self, *, timeout: float = 5.0, enforce_guards: bool = True) -> uidump.Snapshot:
        del timeout
        snap = self._snaps.pop(0) if len(self._snaps) > 1 else self._snaps[0]
        if enforce_guards:
            self.enforce_guards(step="snapshot", snapshot=snap)
        return snap

    def _guard_ctx(self, step: str, snapshot=None, since_line: int = 0) -> guards.GuardContext:
        return guards.GuardContext(
            step=step,
            snapshot=snapshot,
            log_text=self._log_fn(),
            artifacts_dir=self.artifacts_dir,
            vnc=self.vnc,
            dump_dir=self.artifacts_dir,
            since_line=since_line,
        )

    def _guard_ctx_factory(self, step: str):
        return lambda s=None, l=None: guards.GuardContext(
            step=step,
            snapshot=s,
            log_text=l or self._log_fn(),
            artifacts_dir=self.artifacts_dir,
            vnc=self.vnc,
        )

    def enforce_guards(self, *, step: str = "guard_check", snapshot=None, since_line: int = 0, pipeline=None):
        active = pipeline if pipeline is not None else guards.default_pipeline()
        return active.enforce(
            self._guard_ctx(step, snapshot, since_line=since_line),
            capture_bundle=True,
            bundle_dir=self.artifacts_dir,
        )

    def capture_failure(self, step: str, reason: str, *, verdict_class: str = "FAIL", snapshot=None, **_kw):
        from sse2e import failure_bundle

        return failure_bundle.capture_failure_bundle(
            self.artifacts_dir,
            step=step,
            reason=reason,
            verdict_class=verdict_class,
            vnc=self.vnc,
            snapshot=snapshot,
            log_text=self._log_fn(),
        )

    def wait_for(self, predicate, *, step: str = "wait", timeout: float = 10.0, poll: float = 0.25, snapshot_timeout: float = 5.0, guards_pipeline=None, enforce_guards: bool = True, clock=None, sleep=None):
        del snapshot_timeout
        use_clock = clock or self._clock
        use_sleep = sleep or self._sleep
        deadline = use_clock() + timeout
        while use_clock() < deadline:
            snap = self.snapshot(enforce_guards=False)
            if enforce_guards:
                self.enforce_guards(step=step, snapshot=snap, pipeline=guards_pipeline)
            res = predicate(snap)
            if res:
                return snap if res is True else res
            use_sleep(poll)
        from sse2e import waits

        raise waits.WaitTimeoutError(f"timeout waiting for {step}", step=step, timeout=timeout, attempts=1)

    def click(self, x: int, y: int, *, settle: float = 0.2, snapshot=None) -> None:
        del settle, snapshot
        self.vnc.click(x, y)

    def click_item(self, win: uidump.Window, *, snap=None, settle: float = 0.2, **criteria) -> tuple[int, int]:
        del snap, settle
        it = uidump.find_item(win, **criteria)
        self.vnc.click(*it.rect.center)
        return it.rect.center

    def key(self, name: str) -> None:
        self.vnc.key(name)

    def type_text(self, text: str, *, delay: float = 0.0) -> None:
        self.vnc.type_text(text, delay=delay)

    def capture_screen(self, path: Path | str) -> None:
        self.vnc.capture(str(path))


def test_runner_respects_layering_ocr_policy_and_pyflakes():
    src_path = E2E_DIR / "run_audion_workload.py"
    src = src_path.read_text(encoding="utf-8")
    assert "tesseract" not in src
    tree = ast.parse(src)
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            for alias in node.names:
                assert not alias.name.startswith("run_")
        elif isinstance(node, ast.ImportFrom):
            mod = node.module or ""
            assert not mod.startswith("run_")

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
    pyflakes_api.checkPath(str(src_path), collector)
    pyflakes_api.checkPath(str(Path(__file__)), collector)
    assert collector.issues == []


def test_parse_altivec_census_and_config_cli():
    log = "\n".join(
        [
            "[ALTIVEC-CENSUS] armed version=1 pid=101",
            "[ALTIVEC-CENSUS] phase=ready epoch=0 bridge_total=1000 altivec_total=100 explicit=40 implicit=10 native_forced=50 unknown_op4=0 distinct_forms=3",
            "[ALTIVEC-CENSUS] top rank=1 form=lvx route=native-forced encoding=31/103 hits=50 pct_altivec=50.0 pct_bridge=5.0 first_pc=500f507c",
            "[ALTIVEC-CENSUS] phase=shutdown-request epoch=0 bridge_total=5000 altivec_total=600 explicit=240 implicit=60 native_forced=300 unknown_op4=0 distinct_forms=4",
            "[ALTIVEC-CENSUS] top rank=1 form=vmladduhm route=explicit encoding=4/34 hits=400 pct_altivec=66.7 pct_bridge=8.0 first_pc=3f975e18",
            "[ALTIVEC-CENSUS] top rank=2 form=lvx route=native-forced encoding=31/103 hits=200 pct_altivec=33.3 pct_bridge=4.0 first_pc=500f507c",
        ]
    )
    parsed = audion.parse_altivec_census(log)
    assert parsed["armed"] is True
    assert parsed["unknown_op4"] == 0
    assert parsed["delta_ready_to_shutdown"] == {
        "bridge_total": 4000,
        "altivec_total": 500,
        "explicit": 200,
        "implicit": 50,
        "native_forced": 250,
    }
    assert parsed["unique_first_pcs"] == ["3f975e18", "500f507c"]
    assert [f["form"] for f in parsed["top_forms"]] == ["vmladduhm", "lvx"]

    cfg, out_dir = audion.parse_config(["--encoder", "pmlame", "--altivec", "off", "--skip-opc4", "--verify-playback", "--slot", "2"])
    assert cfg.encoder == "pmlame"
    assert cfg.altivec is False
    assert cfg.skip_opc4 is True
    assert cfg.verify_playback is True
    assert cfg.slot == 2
    assert out_dir is None
    assert audion.build_audion_journey(cfg).name == "audion-pmlame-interp-opc4"

    # #3578: --altivec off controls OldWorld 'ppcf' Gestalt only; never label it "scalar".
    cfg_pref_off, _ = audion.parse_config(["--altivec", "off"])
    assert audion._mode_label(cfg_pref_off) != "scalar"
    assert audion._mode_label(cfg_pref_off) == "altivec-pref-off"
    assert audion.build_audion_journey(cfg_pref_off).name == "audion-default-altivec-pref-off"

    # #3536 Phase 2: --cpu-model g3 selects true v02.28 G3 scalar mode via NS_CPU_MODEL=g3.
    cfg_g3, _ = audion.parse_config(["--cpu-model", "g3", "--verify-playback"])
    assert cfg_g3.cpu_model == "g3"
    assert audion._mode_label(cfg_g3) == "g3-scalar"
    assert audion.build_audion_journey(cfg_g3).name == "audion-default-g3-scalar"
    cfg_g4, _ = audion.parse_config(["--cpu-model", "g4"])
    assert cfg_g4.cpu_model == "g4"
    assert audion._mode_label(cfg_g4) == "altivec"
    with pytest.raises(ValueError, match="unknown cpu_model"):
        audion.AudionConfig(cpu_model="g5")

    cpu_id = audion.parse_cpu_identity(
        "\n".join(
            [
                "[CPU-MODEL] model=g3 pvr=0x00080000 of_node=/cpus/PowerPC,750@0 source=env",
                "[FORCE_AV] sysv=0x00000922 | readback:err=0 features=0x00000003 vectorBit(0x10)=clear",
                "[EXC] PROGRAM delivered #1: srr0=00f113dc word=7c00488e slot=n/a -> entry=00f14b80",
            ]
        )
    )
    assert cpu_id["cpu_model_line"] == "[CPU-MODEL] model=g3 pvr=0x00080000 of_node=/cpus/PowerPC,750@0 source=env"
    assert "vectorBit(0x10)=clear" in (cpu_id["force_av_line"] or "")
    assert len(cpu_id["program_exc_lines"]) == 1


def _make_stateful_driver(
    tmp_path: Path,
    *,
    with_startup_modals: bool = False,
    with_unreg_prompt: bool = False,
    with_save_dialog: bool = False,
    crash_on_play: bool = False,
):
    clock = _FakeClock()
    desk = _win("Desktop", role="desktop", bounds=(0, 20, 640, 480))
    vol_win = _win("Audion302", bounds=(20, 40, 400, 300))
    fold_win = _win("Audion 3.0.2", bounds=(30, 50, 410, 310))
    ctl_win = _win("Control Window 1", bounds=(10, 30, 334, 170))
    elist_win = _win(
        "eList Signup",
        bounds=(100, 100, 420, 300),
        items=[{"index": 1, "type": "button", "text": "Cancel", "enabled": True, "actionable": True, "rect": {"left": 320, "top": 260, "right": 390, "bottom": 280}}],
    )
    inet_dlg = _dialog_win("", ptr="0xinet", buttons=("OK", "Cancel"), static_texts=("Would you like to make Audion the helper application for Internet MP3 links?",))
    unreg_dlg = _dialog_win("", ptr="0xunreg", buttons=("OK", "Purchase", "Don't Save"), static_texts=("Encoder is unregistered",))
    console_pre = _win(
        "Console",
        bounds=(70, 250, 608, 470),
        items=[{"index": 10, "type": "button", "text": "Name", "enabled": True, "actionable": True, "rect": {"left": 77, "top": 279, "right": 202, "bottom": 300}}],
    )
    console_sel = _win(
        "Console",
        bounds=(70, 250, 608, 470),
        items=[
            {"index": 6, "type": "button", "text": "Settings", "enabled": True, "actionable": True, "rect": {"left": 238, "top": 376, "right": 320, "bottom": 396}},
            {"index": 12, "type": "button", "text": "Enabled", "enabled": True, "actionable": True, "value": 0, "rect": {"left": 235, "top": 274, "right": 306, "bottom": 296}},
        ],
    )
    console_enabled = _win(
        "Console",
        bounds=(70, 250, 608, 470),
        items=[
            {"index": 6, "type": "button", "text": "Settings", "enabled": True, "actionable": True, "rect": {"left": 238, "top": 376, "right": 320, "bottom": 396}},
            {"index": 12, "type": "button", "text": "Enabled", "enabled": True, "actionable": True, "value": 1, "rect": {"left": 235, "top": 274, "right": 306, "bottom": 296}},
        ],
    )
    prog_win = _win("Encoding Progress", ptr="0xprog", bounds=(179, 182, 460, 265))
    crash_dlg = _dialog_win("", ptr="0xerr3", buttons=("OK",), static_texts=("The application “Audion 3” has unexpectedly quit, because an error of type 3 occurred.",))

    state = {
        "phase": "finder_desktop",
        "nonce": 0,
        "launched_once": False,
        "desktop_clicked": False,
        "open_folder_entered": False,
        "save_folder_entered": False,
        "edit_focused": True,
        "last_typed": "",
        "save_typed": False,
        "encode_polls": 0,
        "play_polls": 0,
        "aiff_played": False,
    }
    log_lines = [
        "[UI-AUTH] AF0-LIVE t_ms=10 phase=0 from=0000 to=0000",
        "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=90 (1.5s)",
        "[APP] frontApp='Finder' modal=0 win=0x0001 title='Desktop' ticks=95",
    ]

    def _draw_menus(img: Image.Image, menu_x: int, _menu_y: int) -> None:
        if menu_x >= 130:
            _draw_boxed_menu(img, (130, 19, 310, 62), ["Console", "Encode Item..."])
        elif menu_x < 74:
            _draw_boxed_menu(img, (38, 19, 168, 82), ["Open…", "Close", "Quit"])
        else:
            _draw_boxed_menu(img, (74, 19, 204, 62), ["Play", "Stop"])

    def _draw_submenu(img: Image.Image, _mx: int, _ix: int, _iy: int) -> None:
        _draw_boxed_menu(img, (310, 22, 440, 50), ["Encoders…"])

    class _RigVnc(_FakeMenuVnc):
        def key(self, name: str) -> None:
            super().key(name)
            p = state["phase"]
            if name == "super-o":
                if p == "finder_desktop":
                    state["phase"] = "finder_vol"
                elif p == "finder_vol":
                    state["phase"] = "finder_folder"
                elif p in ("finder_folder", "finder_quit"):
                    log_lines.append("[APP] t_ms=100 app='Audion'")
                    show_modals = with_startup_modals and not state["launched_once"]
                    state["launched_once"] = True
                    if show_modals:
                        log_lines.append("[APP] frontApp='Audion 3' modal=1 win=0x1111 title='' ticks=130")
                    state["phase"] = "startup_inet" if show_modals else "audion_main"
            elif name == "super-q":
                log_lines.append("[APP] t_ms=500 app='Finder'")
                state["phase"] = "finder_quit"
            elif name == "super-w" and p in ("finder_vol", "finder_folder"):
                state["phase"] = "finder_desktop"
            elif name == "tab" and p == "save_dlg":
                state["edit_focused"] = not state["edit_focused"]
                state["nonce"] += 1
            elif name == "return" and p == "save_dlg" and state["last_typed"] == "untitled":
                state["save_folder_entered"] = True
                state["last_typed"] = ""
                state["nonce"] += 1

        def type_text(self, text: str, delay: float = 0.0) -> None:
            super().type_text(text, delay=delay)
            state["last_typed"] = text
            if state["phase"] == "save_dlg" and state["edit_focused"] and text:
                state["save_typed"] = True
                state["nonce"] += 1

        def click(self, x: int, y: int, settle: float = 0.2) -> None:
            super().click(x, y, settle=settle)
            p = state["phase"]
            state["nonce"] += 1
            if p == "startup_inet":
                state["phase"] = "startup_elist"
            elif p == "startup_elist":
                state["phase"] = "audion_main"
            elif p == "console_pre" and (x, y) == (139, 344):
                state["phase"] = "console_sel"
            elif p == "console_sel":
                state["phase"] = "console_en"
            elif p in ("encode_open_dlg", "play_open_dlg"):
                # Desktop button is centered at (420, 290); Open/Choose button is centered at (420, 230).
                if y >= 275:
                    state["desktop_clicked"] = True
                    state["last_typed"] = ""
                elif (
                    not state["open_folder_entered"]
                    and state["last_typed"] == "Audion302"
                ):
                    state["open_folder_entered"] = True
                    state["last_typed"] = ""
                elif p == "encode_open_dlg":
                    state["open_folder_entered"] = False
                    state["last_typed"] = ""
                    if with_unreg_prompt:
                        state["phase"] = "unreg_dlg"
                    elif with_save_dialog:
                        state["desktop_clicked"] = False
                        state["save_folder_entered"] = False
                        state["save_typed"] = False
                        state["edit_focused"] = True
                        state["phase"] = "save_dlg"
                    else:
                        state["encode_polls"] = 0
                        state["phase"] = "encoding"
                else:
                    state["open_folder_entered"] = False
                    state["last_typed"] = ""
                    if not state["aiff_played"]:
                        state["aiff_played"] = True
                        state["phase"] = "audion_playing"
                    else:
                        state["phase"] = "error3_modal" if crash_on_play else "audion_playing"
            elif p == "unreg_dlg":
                if with_save_dialog:
                    state["desktop_clicked"] = False
                    state["save_folder_entered"] = False
                    state["save_typed"] = False
                    state["edit_focused"] = True
                    state["phase"] = "save_dlg"
                else:
                    state["encode_polls"] = 0
                    state["phase"] = "encoding"
            elif p == "save_dlg":
                if 340 <= y <= 358:
                    state["edit_focused"] = True
                elif y >= 275:
                    state["desktop_clicked"] = True
                    state["last_typed"] = ""
                elif y < 250:
                    state["encode_polls"] = 0
                    state["phase"] = "encoding"

        def held_menu_review_select(self, origin_x: int, origin_y: int, path: str, review, *, settle: float = 1.5):
            bounds = super().held_menu_review_select(origin_x, origin_y, path, review, settle=settle)
            state["nonce"] += 1
            if 130 <= origin_x <= 184:  # Tools -> Encode Item...
                state["desktop_clicked"] = False
                state["open_folder_entered"] = False
                state["last_typed"] = ""
                state["phase"] = "encode_open_dlg"
            elif 38 <= origin_x < 74:
                if state["phase"] == "console_en" or (41 <= bounds[1] < 61):
                    state["phase"] = "audion_main"
                elif bounds[1] >= 61:
                    log_lines.append("[APP] t_ms=500 app='Finder'")
                    state["phase"] = "finder_quit"
                else:  # File -> Open…
                    state["desktop_clicked"] = False
                    state["open_folder_entered"] = False
                    state["last_typed"] = ""
                    state["phase"] = "play_open_dlg"
            elif 74 <= origin_x < 130:
                if state["phase"] == "audion_playing":
                    state["phase"] = "audion_main"
                else:
                    state["phase"] = "audion_playing"
            return bounds

        def submenu_select(self, menu_x: int, parent_x: int, parent_y: int, item_x: int, item_y: int, *, menu_y: int = 10, settle: float = 1.0) -> None:
            super().submenu_select(menu_x, parent_x, parent_y, item_x, item_y, menu_y=menu_y, settle=settle)
            state["nonce"] += 1
            state["phase"] = "console_pre"

    vnc = _RigVnc(menu_renderer=_draw_menus, submenu_renderer=_draw_submenu)

    class _RigDriver(_ScriptedDriver):
        def enforce_guards(self, *, step: str = "guard_check", snapshot=None, since_line: int = 0, pipeline=None):
            active = pipeline if pipeline is not None else audion.audion_guard_pipeline()
            return super().enforce_guards(
                step=step,
                snapshot=snapshot,
                since_line=since_line,
                pipeline=active,
            )

        def snapshot(self, *, timeout: float = 5.0, enforce_guards: bool = True) -> uidump.Snapshot:
            del timeout
            state["nonce"] += 1
            nonce = f"n{state['nonce']}"
            p = state["phase"]
            snap: uidump.Snapshot
            if p == "finder_desktop":
                snap = _snap([desk], owner_name="Finder", nonce=nonce, ticks=100)
            elif p == "finder_vol":
                snap = _snap([vol_win, desk], owner_name="Finder", nonce=nonce, ticks=110)
            elif p in ("finder_folder", "finder_quit"):
                snap = _snap([fold_win, desk], owner_name="Finder", nonce=nonce, ticks=120)
            elif p == "startup_inet":
                snap = _snap([inet_dlg, ctl_win], owner_name="Audion 3", modal=True, front_dialog_record=True, nonce=nonce, ticks=130)
            elif p == "startup_elist":
                snap = _snap([elist_win, ctl_win], owner_name="Audion 3", nonce=nonce, ticks=140)
            elif p == "console_pre":
                snap = _snap([console_pre, ctl_win], owner_name="Audion 3", nonce=nonce, ticks=150)
            elif p == "console_sel":
                snap = _snap([console_sel, ctl_win], owner_name="Audion 3", nonce=nonce, ticks=160)
            elif p == "console_en":
                snap = _snap([console_enabled, ctl_win], owner_name="Audion 3", nonce=nonce, ticks=170)
            elif p == "encode_open_dlg":
                dlg = _dialog_win("Select File to Encode", ptr="0xopen1", buttons=("Open", "Cancel", "Desktop"), open_enabled=True, desktop_enabled=not state["desktop_clicked"])
                snap = _snap([dlg, ctl_win], owner_name="Audion 3", front_dialog_record=True, nonce=nonce, ticks=180)
            elif p == "unreg_dlg":
                snap = _snap([unreg_dlg, ctl_win], owner_name="Audion 3", front_dialog_record=True, nonce=nonce, ticks=190)
            elif p == "save_dlg":
                dlg = _dialog_win("Save", ptr="0xsave", buttons=("Save", "Cancel", "Desktop"), desktop_enabled=not state["desktop_clicked"], with_edit=True)
                dlg["items"][-1]["live"]["focused"] = state["edit_focused"]
                if state["save_typed"]:
                    dlg["items"][-1]["text"] = "AudionOut.mp3"
                    dlg["items"][-1]["live"]["text"] = "AudionOut.mp3"
                    dlg["items"][-1]["live"]["length"] = len("AudionOut.mp3")
                snap = _snap([dlg, ctl_win], owner_name="Audion 3", front_dialog_record=True, nonce=nonce, ticks=200)
            elif p == "encoding":
                state["encode_polls"] += 1
                if state["encode_polls"] <= 2:
                    snap = _snap([prog_win, ctl_win], owner_name="Audion 3", nonce=nonce, ticks=200 + state["encode_polls"] * 40)
                else:
                    state["phase"] = "audion_main"
                    snap = _snap([ctl_win], owner_name="Audion 3", nonce=nonce, ticks=400)
            elif p == "play_open_dlg":
                dlg = _dialog_win("Open Audio File", ptr="0xopen2", buttons=("Open", "Cancel", "Desktop"), open_enabled=True, desktop_enabled=not state["desktop_clicked"])
                snap = _snap([dlg, ctl_win], owner_name="Audion 3", front_dialog_record=True, nonce=nonce, ticks=420)
            elif p == "error3_modal":
                snap = _snap([crash_dlg, ctl_win], owner_name="Finder", modal=True, front_dialog_record=True, nonce=nonce, ticks=430)
            elif p == "audion_playing":
                state["play_polls"] += 1
                ctl_playing = _audion_menus(play_enabled=False, stop_enabled=True)
                snap = _snap([ctl_win], owner_name="Audion 3", menu_bar=ctl_playing, nonce=nonce, ticks=440 + state["play_polls"] * 10)
            else:
                snap = _snap([ctl_win], owner_name="Audion 3", nonce=nonce, ticks=500)
            if enforce_guards:
                self.enforce_guards(step="snapshot", snapshot=snap)
            return snap

    drv = _RigDriver([], vnc=vnc, clock=clock, artifacts_dir=tmp_path, log_fn=lambda: "\n".join(log_lines) + "\n")
    return drv, vnc, clock


def test_audion_journey_default_encoder_direct_to_desktop_and_quit(tmp_path):
    drv, vnc, clock = _make_stateful_driver(
        tmp_path, with_startup_modals=True, with_unreg_prompt=True
    )
    ctx = journey.JourneyContext(driver=drv, artifacts_dir=tmp_path, state={}, clock=clock, sleep=clock.sleep)
    res = journey.JourneyRunner().run(audion.build_audion_journey(audion.AudionConfig(encoder="default")), ctx)
    assert res.ok, res.reason
    assert ctx.state["saved_via_dialog"] is False
    assert ctx.state["dismissed_startup"] == ["modal:internet-mp3-helper->Cancel", "document:eList Signup->Cancel"]
    assert ("type", "audion-f", 0.04) in vnc.events


def test_audion_journey_pmlame_submenu_save_dialog_and_unexpected_modal_guard(tmp_path):
    drv, vnc, clock = _make_stateful_driver(tmp_path, with_save_dialog=True)
    ctx = journey.JourneyContext(driver=drv, artifacts_dir=tmp_path, state={}, clock=clock, sleep=clock.sleep)
    res = journey.JourneyRunner().run(audion.build_audion_journey(audion.AudionConfig(encoder="pmlame")), ctx)
    assert res.ok, res.reason
    assert ctx.state["saved_via_dialog"] is True
    assert ("click", 139, 344) in vnc.events

    crash_dlg = uidump.Window(_dialog_win("", buttons=("OK",), static_texts=("The application “Audion 3” has unexpectedly quit, because an error of type 3 occurred.",)))
    dummy_snap = drv.snapshot(enforce_guards=False)
    assert audion._is_expected_post_encode_open_modal(dummy_snap, crash_dlg) is False
    unreg_win = uidump.Window(_dialog_win("", buttons=("OK",), static_texts=("Encoder is unregistered",)))
    assert audion._is_expected_post_encode_open_modal(dummy_snap, unreg_win) is True


def test_audion_run_once_missing_asset_returns_unmeasured_and_playback_score(tmp_path):
    rc = audion.main(["--disc", str(tmp_path / "missing.img"), "--artifacts-dir", str(tmp_path / "art")])
    assert rc == 4
    result = json.loads((tmp_path / "art" / "result.json").read_text())
    assert result["verdict"] == "UNMEASURED"

    pcm = tmp_path / "out.pcm"
    pcm.write_bytes(b"\x00\x00\x00\x00" + b"\x01\x00\xff\xff" * 4)
    log = "\n".join(
        [
            "Using SDL/disk audio output",
            "Audio: 44100 Hz, 16-bit, 2 ch, 4096 frames/block",
            "[AUDIO-OUT] burst=1 start_ms=10 end_ms=20 src_frames=100 out_frames=100 peak=100 sources=native audible=1",
            "[AUDIO-OUT] burst=2 start_ms=900 end_ms=910 src_frames=50 out_frames=50 peak=50 sources=native audible=1",
            "[AUDIO-OUT] when=exit frames=150 out_nonsilent=150 peak=100 device_open=1 driver=sdl3",
        ]
    )
    score = audion.score_playback_audio(log, pcm, play_start_line=2, play_end_line=3)
    assert score["verdict"] == "PASS"
    assert score["window_audible_bursts"] == 1
    assert score["pcm_nonzero_frames"] == 4


def test_audion_journey_verify_playback_passing_and_error_type_3_fail_closed(tmp_path):
    ok_dir = tmp_path / "ok"
    ok_dir.mkdir()
    drv_ok, vnc_ok, clock_ok = _make_stateful_driver(ok_dir, crash_on_play=False)
    ctx_ok = journey.JourneyContext(driver=drv_ok, artifacts_dir=ok_dir, state={}, clock=clock_ok, sleep=clock_ok.sleep)
    res_ok = journey.JourneyRunner().run(audion.build_audion_journey(audion.AudionConfig(verify_playback=True)), ctx_ok)
    assert res_ok.ok, res_ok.reason
    assert vnc_ok.events.count(("key", "super-up")) == 2
    assert ("type", "audion-f", 0.04) in vnc_ok.events
    assert ("type", "-audion", 0.04) in vnc_ok.events
    assert "aiff_play_start_line" in ctx_ok.state and "aiff_play_end_line" in ctx_ok.state
    assert "play_start_line" in ctx_ok.state and "play_end_line" in ctx_ok.state

    err_dir = tmp_path / "err"
    err_dir.mkdir()
    drv_err, _vnc_err, clock_err = _make_stateful_driver(err_dir, crash_on_play=True)
    ctx_err = journey.JourneyContext(driver=drv_err, artifacts_dir=err_dir, state={}, clock=clock_err, sleep=clock_err.sleep)
    res_err = journey.JourneyRunner().run(audion.build_audion_journey(audion.AudionConfig(verify_playback=True)), ctx_err)
    assert not res_err.ok
    assert res_err.failed_step == "verify_playback"
    assert "modal_alert" in res_err.reason


def test_audion_run_once_boot_admission_error_returns_unmeasured(tmp_path):
    disc = tmp_path / "audion.img"
    disc.write_bytes(b"img")
    disk = tmp_path / "sys.dsk"
    disk.write_bytes(b"dsk")

    class _RefusedSession:
        def __init__(self, *_a, **_kw) -> None:
            self.boot_log = tmp_path / "missing.log"

        def start(self):
            raise session_mod.BootAdmissionError("VM-on shared boot requires outer ns-boot-lock.sh admission")

        def log_text(self) -> str:
            return ""

        def close(self) -> None:
            pass

    res = audion.run_once(
        audion.AudionConfig(disc_image=disc),
        tmp_path / "art",
        disk_resolver=lambda _name: disk,
        session_factory=_RefusedSession,
    )
    assert res["verdict"] == "UNMEASURED"
    assert res["exit_code"] == 4
    assert "ns-boot-lock.sh" in res["error"]


def test_audion_guard_pipeline_allows_audion_untitled_log_and_blocks_finder_modal():
    pipeline = audion.audion_guard_pipeline()
    audion_log = "\n".join(
        [
            "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=90 (1.5s)",
            "[APP] frontApp='Audion 3' modal=1 win=0x1111 title='' ticks=130",
        ]
    )
    assert [
        f for f in pipeline.check(guards.GuardContext(step="check", log_text=audion_log))
        if f.is_blocking
    ] == []

    finder_log = "\n".join(
        [
            "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=90 (1.5s)",
            "[APP] frontApp='Finder' modal=1 win=0x9999 title='' ticks=430",
        ]
    )
    finder_findings = [
        f for f in pipeline.check(guards.GuardContext(step="check", log_text=finder_log))
        if f.is_blocking
    ]
    assert len(finder_findings) == 1
    assert finder_findings[0].guard == "system_alert"


def test_audion_run_once_pass_failed_journey_and_lease_crashes(tmp_path, monkeypatch):
    disc = tmp_path / "audion.img"
    disc.write_bytes(b"img")
    disk = tmp_path / "sys.dsk"
    disk.write_bytes(b"dsk")

    orig_ctx_cls = audion.journey.JourneyContext
    healthy_log = "\n".join(
        [
            "[UI-AUTH] AF0-LIVE t_ms=10 phase=0 from=0000 to=0000",
            "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=90 (1.5s)",
            "[APP] frontApp='Finder' modal=0 win=0x0001 title='Desktop' ticks=95",
            "[ARCHITECTURE] architecture=coherent vm=on",
            "[VM-STATE] policy=guest-controlled source=default(scope=exact-v02.28/coherent/256MiB) (#1897, #3451)",
            "[VM-STATE] state=guest-controlled source=default(scope=exact-v02.28/coherent/256MiB) (#1897)",
            "[XLATE] VM-SHADOW DECLINED",
            "[JIT-FASTPATH] when=exit state=LIVE probe_hits=100 probe_miss_mask=0 mask_miss_pct=0.0 held_now=none held_while_off=none off_checks=0",
        ]
    )

    def _run_case(
        case_dir: Path,
        *,
        crash_on_play: bool = False,
        verify_playback: bool = False,
        pre_journey_crash: bool = False,
        mid_journey_crash: bool = False,
    ) -> tuple[dict[str, Any], dict[str, int]]:
        case_dir.mkdir()
        art = case_dir / "art"
        art.mkdir()
        calls = {"shutdown": 0, "close": 0, "snap": 0}
        drv, vnc, fake_clock = _make_stateful_driver(art, crash_on_play=crash_on_play)

        def _fake_ctx(*args, **kwargs):
            kwargs.setdefault("clock", fake_clock)
            kwargs.setdefault("sleep", fake_clock.sleep)
            return orig_ctx_cls(*args, **kwargs)

        monkeypatch.setattr(audion.journey, "JourneyContext", _fake_ctx)

        class _Runner:
            def guest_exit_outcome(self):
                return {"exit": 139, "timed_out": False, "lease_exit_status": "139"}

        class _Sess:
            def __init__(self, _src, _dump, **kw) -> None:
                self._clone_dest = Path(kw["clone_dest"])
                self._runner = _Runner()
                self.runner = self._runner
                self.boot_log = art / "missing.log"

            def start(self):
                self._clone_dest.parent.mkdir(parents=True, exist_ok=True)
                self._clone_dest.write_bytes(b"clone")
                return SimpleNamespace(to_dict=lambda: {"emu_pid": 4242, "start": 100})

            def attach_vnc(self, timeout: float = 15.0):
                del timeout
                return vnc

            def shutdown(self, timeout: float = 90.0):
                del timeout
                calls["shutdown"] += 1
                return {"exit_code": 0, "powerdown": True}

            def close(self) -> None:
                calls["close"] += 1

            def log_text(self) -> str:
                return healthy_log

        if mid_journey_crash:
            orig_snap = drv.snapshot

            def _boom_snap(*, timeout: float = 5.0, enforce_guards: bool = True):
                calls["snap"] += 1
                if calls["snap"] >= 10:
                    raise session_mod.LifecycleLeaseExited("guest exited (status=139)")
                return orig_snap(timeout=timeout, enforce_guards=enforce_guards)

            drv.snapshot = _boom_snap

        def _pre_restore(*_a, **_kw):
            if pre_journey_crash:
                raise session_mod.LifecycleLeaseExited("guest exited during settle (status=139)")

        res = audion.run_once(
            audion.AudionConfig(disc_image=disc, verify_playback=verify_playback),
            art,
            disk_resolver=lambda _n: disk,
            session_factory=_Sess,
            driver_factory=lambda _s, **_kw: drv,
            await_boot_ready_fn=lambda *_a, **_kw: True,
            await_ready_fn=lambda *_a, **_kw: True,
            restore_settle_fn=_pre_restore,
            extract_fn=lambda _img, out_mp3, target_name="": (
                out_mp3.write_bytes(b"mp3"),
                {"bytes": 3, "sha256": "abc", "target": target_name},
            )[1],
            verify_audio_fn=lambda _mp3, _wav: {
                "afinfo_rc": 0,
                "afconvert_rc": 0,
                "wav_bytes": 100,
                "wav_sha256": "def",
                "wav_nonzero_frames": 4,
            },
        )
        return res, calls

    res_ok, calls_ok = _run_case(tmp_path / "pass")
    assert res_ok["verdict"] == "PASS"
    assert res_ok["exit_code"] == 0
    assert calls_ok["shutdown"] == 1
    assert calls_ok["close"] >= 1
    assert res_ok["bootLogReceipts"]["jitFastPathState"] == "LIVE"
    assert res_ok["vm_policy"]["failures"] == []

    res_modal, calls_modal = _run_case(
        tmp_path / "modal", crash_on_play=True, verify_playback=True
    )
    assert res_modal["verdict"] == "FAIL"
    assert res_modal["exit_code"] == 1
    assert calls_modal["shutdown"] == 0
    assert calls_modal["close"] >= 1
    assert res_modal["bootLogReceipts"]["jitFastPathState"] == "LIVE"

    res_pre, calls_pre = _run_case(tmp_path / "pre_crash", pre_journey_crash=True)
    assert res_pre["verdict"] == "FAIL"
    assert res_pre["exit_code"] == 1
    assert calls_pre["shutdown"] == 0
    assert res_pre["lease_refusal"]["verdict"] == "FAIL"
    assert res_pre["bootLogReceipts"]["jitFastPathState"] == "LIVE"

    res_mid, calls_mid = _run_case(tmp_path / "mid_crash", mid_journey_crash=True)
    assert res_mid["verdict"] == "FAIL"
    assert res_mid["exit_code"] == 1
    assert calls_mid["shutdown"] == 0


def test_extract_saved_mp3_strict_target_and_wav_nonzero_frames(tmp_path, monkeypatch):
    class _FakeVol:
        def catalog_inventory(self):
            return [
                {
                    "type": "file",
                    "name": "other-song.mp3",
                    "path": "/Desktop Folder/other-song.mp3",
                    "dataFork": {"size": 123, "totalBlocks": 1, "extentCoverage": "full", "extents": [(1, 1)]},
                }
            ]

    class _FakeReader:
        def __init__(self, _img) -> None:
            pass

        def close(self) -> None:
            pass

    monkeypatch.setattr(audion.hfsplus, "Reader", _FakeReader)
    monkeypatch.setattr(audion.hfsplus, "parse_apm", lambda _r: [])
    monkeypatch.setattr(audion.hfsplus, "select_volume", lambda _r, _p: (0, _FakeVol(), None))

    img = tmp_path / "clone.dsk"
    img.write_bytes(b"dsk")
    with pytest.raises(RuntimeError, match="no non-empty .mp3 file"):
        audion.extract_saved_mp3(img, tmp_path / "out.mp3", target_name="-audion-fixture-30s.aiff.mp3")

    silent_wav = tmp_path / "silent.wav"
    with wave.open(str(silent_wav), "wb") as wf:
        wf.setnchannels(2)
        wf.setsampwidth(2)
        wf.setframerate(44100)
        wf.writeframes(b"\x00\x00\x00\x00" * 4)
    assert audion._wav_nonzero_frames(silent_wav) == 0

    loud_wav = tmp_path / "loud.wav"
    with wave.open(str(loud_wav), "wb") as wf:
        wf.setnchannels(2)
        wf.setsampwidth(2)
        wf.setframerate(44100)
        wf.writeframes(b"\x00\x00\x00\x00" + b"\x01\x00\xff\xff" * 3)
    assert audion._wav_nonzero_frames(loud_wav) == 3


def test_audion_run_once_cpu_model_propagation_and_receipt_fail_closed(tmp_path, monkeypatch):
    disc = tmp_path / "audion.img"
    disc.write_bytes(b"img")
    disk = tmp_path / "sys.dsk"
    disk.write_bytes(b"dsk")
    orig_ctx_cls = audion.journey.JourneyContext

    def _run_case(case_dir: Path, *, include_g3_receipt: bool) -> tuple[dict[str, Any], dict[str, str]]:
        case_dir.mkdir()
        art = case_dir / "art"
        art.mkdir()
        drv, vnc, fake_clock = _make_stateful_driver(art)
        seen_env: dict[str, str] = {}
        log_lines = [
            "[UI-AUTH] AF0-LIVE t_ms=10 phase=0 from=0000 to=0000",
            "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=90 (1.5s)",
            "[APP] frontApp='Finder' modal=0 win=0x0001 title='Desktop' ticks=95",
            "[ARCHITECTURE] architecture=coherent vm=on",
            "[VM-STATE] policy=guest-controlled source=default(scope=exact-v02.28/coherent/256MiB) (#1897, #3451)",
            "[VM-STATE] state=guest-controlled source=default(scope=exact-v02.28/coherent/256MiB) (#1897)",
            "[XLATE] VM-SHADOW DECLINED",
            "[JIT-FASTPATH] when=exit state=LIVE probe_hits=100 probe_miss_mask=0 mask_miss_pct=0.0 held_now=none held_while_off=none off_checks=0",
        ]
        if include_g3_receipt:
            log_lines.append("[CPU-MODEL] model=g3 pvr=0x00080000 of_node=/cpus/PowerPC,750@0 source=env")
            log_lines.append("[FORCE_AV] sysv=0x00000922 | readback:err=0 features=0x00000003 vectorBit(0x10)=clear")
        log_text = "\n".join(log_lines)

        def _fake_ctx(*args, **kwargs):
            kwargs.setdefault("clock", fake_clock)
            kwargs.setdefault("sleep", fake_clock.sleep)
            return orig_ctx_cls(*args, **kwargs)

        monkeypatch.setattr(audion.journey, "JourneyContext", _fake_ctx)

        class _Sess:
            def __init__(self, _src, _dump, **kw) -> None:
                seen_env.update(kw.get("extra_env") or {})
                self._clone_dest = Path(kw["clone_dest"])
                self.runner = SimpleNamespace()
                self.boot_log = art / "missing.log"

            def start(self):
                self._clone_dest.parent.mkdir(parents=True, exist_ok=True)
                self._clone_dest.write_bytes(b"clone")
                return SimpleNamespace(to_dict=lambda: {"emu_pid": 4242, "start": 100})

            def attach_vnc(self, timeout: float = 15.0):
                del timeout
                return vnc

            def shutdown(self, timeout: float = 90.0):
                del timeout
                return {"exit_code": 0, "powerdown": True}

            def close(self) -> None:
                pass

            def log_text(self) -> str:
                return log_text

        res = audion.run_once(
            audion.AudionConfig(disc_image=disc, cpu_model="g3"),
            art,
            disk_resolver=lambda _n: disk,
            session_factory=_Sess,
            driver_factory=lambda _s, **_kw: drv,
            await_boot_ready_fn=lambda *_a, **_kw: True,
            await_ready_fn=lambda *_a, **_kw: True,
            restore_settle_fn=lambda *_a, **_kw: None,
            extract_fn=lambda _img, out_mp3, target_name="": (
                out_mp3.write_bytes(b"mp3"),
                {"bytes": 3, "sha256": "abc", "target": target_name},
            )[1],
            verify_audio_fn=lambda _mp3, _wav: {
                "afinfo_rc": 0,
                "afconvert_rc": 0,
                "wav_bytes": 100,
                "wav_sha256": "def",
                "wav_nonzero_frames": 4,
            },
        )
        return res, seen_env

    res_ok, env_ok = _run_case(tmp_path / "g3_ok", include_g3_receipt=True)
    assert env_ok["NS_CPU_MODEL"] == "g3"
    assert res_ok["verdict"] == "PASS"
    assert res_ok["config"]["cpu_model"] == "g3"
    assert res_ok["cpu_identity"]["cpu_model_line"].startswith("[CPU-MODEL] model=g3 pvr=0x00080000")

    res_missing, _ = _run_case(tmp_path / "g3_missing", include_g3_receipt=False)
    assert res_missing["verdict"] == "FAIL"
    assert res_missing["exit_code"] == 1
    assert "missing [CPU-MODEL] receipt" in res_missing["error"]


def test_audion_and_fractal_carbon_qualify_quit_via_foreground_v1(monkeypatch, tmp_path):
    import run_fractal_carbon_workload as fc
    from sse2e import driver as driver_mod, finder as finder_mod, session as session_mod, uidump

    assert audion.app_runner.AppWorkloadSpec(
        name="audion", profile="p", runner_name="audion", journey_builder=lambda: None,
        guard_pipeline_factory=lambda: None,
    ).foreground_qualified is True

    requests = []

    class FakeSession:
        extra_env = {"NS_UI_FOREGROUND_SNAPSHOT": "1"}
        foreground_qualified = True
        dump_dir = tmp_path
        artifacts_dir = tmp_path

        def __init__(self):
            self.snapshot_transport = session_mod.FilePollSnapshotTransport(
                tmp_path, qualified=True
            )

        def is_running(self):
            return True

        def log_text(self):
            return ""

    def fake_snapshot(dump_dir, timeout=5.0):
        requests.append((bool(uidump._foreground_requests.get()), timeout))
        return uidump.Snapshot({
            "nonce": f"fg{len(requests)}",
            "ticks": len(requests),
            "frontApp": "Finder",
            "frontProcessName": "Finder",
            "frontWindowIndex": 0,
            "windows": [{
                "index": 0,
                "title": "Desktop",
                "windowClass": "document",
                "role": "desktop",
                "isDialog": False,
                "active": True,
                "visible": True,
                "collapsed": False,
                "contentBounds": {"left": 0, "top": 20, "right": 640, "bottom": 480},
                "structBounds": {"left": 0, "top": 20, "right": 640, "bottom": 480},
                "items": [],
            }],
            "menuBar": {"menus": [{"title": "File"}, {"title": "Special"}]},
        })

    monkeypatch.setattr(uidump, "snapshot", fake_snapshot)
    sess = FakeSession()
    clock = [0.0]
    drv = driver_mod.UiDriver(
        session=sess,
        vnc=type("V", (), {"key": lambda *_a: None})(),
        snapshot_transport=sess.snapshot_transport,
        dump_dir=tmp_path,
        artifacts_dir=tmp_path,
        clock=lambda: clock[0],
        sleep=lambda s: clock.__setitem__(0, clock[0] + s),
    )
    finder_mod.quit_to_finder(
        drv, session=sess, app_name="Audion 3", settle_frames=3, qualified=True
    )
    assert len(requests) >= 3 and all(fg for fg, _t in requests)

    # Confirm Fractal Carbon also passes foreground_qualified=True into run_app_workload.
    assert "foreground_qualified=True" in Path(fc.__file__).read_text()


def test_dropped_audion_open_cannot_start_encoding(tmp_path):
    drv, vnc, clock = _make_stateful_driver(tmp_path)
    send = vnc.key
    dropped = []

    def key(name):
        if name == "super-o" and any(event[:2] == ("type", "Audion 3") for event in vnc.events):
            dropped.append(name)
            return
        send(name)

    vnc.key = key
    ctx = journey.JourneyContext(driver=drv, artifacts_dir=tmp_path, state={}, clock=clock, sleep=clock.sleep)
    res = journey.JourneyRunner().run(audion.build_audion_journey(audion.AudionConfig()), ctx)
    assert dropped == ["super-o"]
    assert not res.ok and "finder_launch_Audion-3" in res.reason
    assert "saved_via_dialog" not in ctx.state
    assert ("type", "audion-f", 0.04) not in vnc.events
