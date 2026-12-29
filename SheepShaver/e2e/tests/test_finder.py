"""Offline unit tests for ``sse2e.finder`` (#3537)."""
from __future__ import annotations

import ast
from pathlib import Path
from types import SimpleNamespace
from typing import Any

import pytest

from sse2e import finder, guards, modal_alert, uidump, waits

E2E_DIR = Path(__file__).resolve().parents[1]


class FakeClock:
    def __init__(self, start: float = 0.0) -> None:
        self.now = start
        self.sleeps: list[float] = []

    def __call__(self) -> float:
        return self.now

    def sleep(self, seconds: float) -> None:
        s = max(0.0, seconds)
        self.sleeps.append(s)
        self.now += s


class FakeVnc:
    def __init__(self) -> None:
        self.events: list[tuple[Any, ...]] = []
        self.geometry: tuple[int, int] | None = None

    def set_guest_geometry(self, w: int | None, h: int | None) -> None:
        self.geometry = (w, h) if w and h else None

    def key(self, name: str) -> None:
        self.events.append(("key", name))

    def type_text(self, text: str, delay: float = 0.0) -> None:
        self.events.append(("type", text, delay))

    def click(self, x: int, y: int, settle: float = 0.2) -> None:
        self.events.append(("click", x, y))

    def capture(self, path: str) -> None:
        Path(path).write_bytes(b"\x89PNG\r\n\x1a\nfakepng")


class FakeDriver:
    """Duck-typed UiDriver exposing .snapshot(), .wait_for(), .vnc, .session, .capture_failure()."""

    def __init__(
        self,
        snaps: list[uidump.Snapshot | Exception],
        *,
        clock: FakeClock,
        vnc: FakeVnc | None = None,
        session: Any = None,
        log_fn=None,
    ) -> None:
        self._snaps = list(snaps)
        self._clock = clock
        self.vnc = vnc or FakeVnc()
        self.session = session
        self._log_fn = log_fn
        self.wait_for_calls: list[str] = []
        self.captured_failures: list[tuple[str, str]] = []

    def snapshot(self, timeout: float = 5.0) -> uidump.Snapshot:
        if not self._snaps:
            raise AssertionError("ran out of scripted snapshots")
        item = self._snaps.pop(0) if len(self._snaps) > 1 else self._snaps[0]
        if isinstance(item, Exception):
            raise item
        return item

    def wait_for(
        self,
        predicate,
        *,
        step: str = "wait",
        timeout: float = 10.0,
        poll: float = 0.25,
        snapshot_timeout: float = 5.0,
        guards_pipeline=None,
        clock=None,
        sleep=None,
    ) -> uidump.Snapshot:
        self.wait_for_calls.append(step)
        return waits.wait_for_snapshot(
            self.snapshot,
            predicate,
            step=step,
            timeout=timeout,
            poll=poll,
            snapshot_timeout=snapshot_timeout,
            guards_pipeline=guards_pipeline,
            session=self.session,
            log_fn=self._log_fn,
            clock=clock or self._clock,
            sleep=sleep or self._clock.sleep,
        )

    def capture_failure(self, *, step: str, reason: str, **_kw) -> None:
        self.captured_failures.append((step, reason))


def _owner(name: str = "Finder", *, psn=(0, 100), type_hex="464e4452", sig_hex="4d414353"):
    return SimpleNamespace(
        named=lambda expected: expected == name,
        psn=psn,
        name_hex=name.encode("mac_roman").hex(),
        type_hex=type_hex,
        signature_hex=sig_hex,
    )


def _win(
    title: str,
    *,
    index: int = 0,
    ptr: str = "0x1000",
    window_class: str = "document",
    is_dialog: bool = False,
    active: bool = True,
    visible: bool = True,
    collapsed: bool = False,
    suspect: bool = False,
    role: str | None = None,
    bounds: tuple[int, int, int, int] = (40, 40, 420, 320),
    struct_bounds: tuple[int, int, int, int] | None = None,
    items: list[dict] | None = None,
) -> dict:
    l, t, r, b = bounds
    sl, st, sr, sb = struct_bounds if struct_bounds is not None else bounds
    d: dict = {
        "index": index,
        "ptr": ptr,
        "title": title,
        "windowClass": window_class,
        "isDialog": is_dialog,
        "active": active,
        "visible": visible,
        "collapsed": collapsed,
        "suspect": suspect,
        "contentBounds": {"left": l, "top": t, "right": r, "bottom": b},
        "structBounds": {"left": sl, "top": st, "right": sr, "bottom": sb},
        "items": items or [],
    }
    if role is not None:
        d["role"] = role
    return d


def _snap(
    windows: list[dict],
    *,
    front: int = 0,
    modal: bool = False,
    front_dialog_record: bool = False,
    owner=None,
    menus: list[str] | None = ("File", "Edit", "View", "Window", "Special"),
    screen: tuple[int, int] = (640, 480),
    nonce: str = "",
    ticks: int = 100,
    dserr: str = "0000",
) -> uidump.Snapshot:
    data: dict = {
        "backend": "A",
        "nonce": nonce or f"n{ticks}",
        "ticks": ticks,
        "screen": {"width": screen[0], "height": screen[1], "depth": 32},
        "modalActive": modal,
        "frontWindowIsDialogRecord": front_dialog_record,
        "frontWindowIndex": front,
        "windows": windows,
        "dserrCode": {"status": "readable", "valueHex": dserr},
    }
    if menus is not None:
        data["menuBar"] = {
            "height": 20,
            "menus": [{"id": 128 + i, "title": m, "enabled": True, "items": []} for i, m in enumerate(menus)],
        }
    snap = uidump.Snapshot(data)
    snap.foreground_process = owner if owner is not None else _owner("Finder")
    return snap


def _desktop_win(*, index: int = 0, active: bool = True, screen=(640, 480)) -> dict:
    return _win(
        "Desktop",
        index=index,
        ptr="0xdesk",
        role="desktop",
        active=active,
        bounds=(0, 20, screen[0], screen[1]),
        struct_bounds=(0, 0, 0, 0),
    )


# ---- Layering & AST checks -------------------------------------------------


def test_finder_respects_layer3_import_boundaries():
    src_path = E2E_DIR / "sse2e" / "finder.py"
    tree = ast.parse(src_path.read_text(encoding="utf-8"))
    forbidden_sse2e = {"driver", "journey"}
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            for alias in node.names:
                assert not alias.name.startswith("run_"), alias.name
                assert alias.name.split(".")[0] != "sse2e" or alias.name.split(".")[1] not in forbidden_sse2e
        elif isinstance(node, ast.ImportFrom):
            mod = node.module or ""
            assert not mod.startswith("run_"), mod
            if mod == "sse2e":
                for alias in node.names:
                    assert alias.name not in forbidden_sse2e, alias.name
            elif mod.startswith("sse2e."):
                assert mod.split(".")[1] not in forbidden_sse2e, mod


# ---- Control Strip exclusion & safe clicking -------------------------------


def test_control_strip_exclusion_avoids_bottom_band_and_explicit_window():
    # Window positioned low on 640x480 so its center (300, 450) lands in bottom 36 px Control Strip.
    low_win = _win("LowFolder", index=0, bounds=(100, 422, 500, 478))
    cs_win = _win("Control Strip", index=1, ptr="0xcs", active=False, bounds=(0, 456, 300, 480))
    desk = _desktop_win(index=2, active=False)
    snap = _snap([low_win, cs_win, desk], screen=(640, 480))

    exclusions = finder.control_strip_exclusion_rects(snap)
    assert any(r.top == 444 and r.bottom == 480 for r in exclusions)
    assert finder.point_in_exclusion_rects(300, 450, exclusions)

    pt = finder.safe_click_point(snap, snap.windows[0])
    assert pt is not None
    assert 100 <= pt[0] < 500 and 422 <= pt[1] < 444
    assert not finder.point_in_exclusion_rects(pt[0], pt[1], exclusions)

    vnc = FakeVnc()
    clicked = finder.click_window(SimpleNamespace(vnc=vnc, snapshot=lambda: snap), snap, snap.windows[0])
    assert clicked == pt
    assert vnc.events == [("click", pt[0], pt[1])]
    assert vnc.geometry == (640, 480)


def test_control_strip_fully_occluding_window_refuses_click():
    strip_only = _win("StripTarget", index=0, bounds=(10, 450, 200, 478))
    desk = _desktop_win(index=1, active=False)
    snap = _snap([strip_only, desk], screen=(640, 480))

    assert finder.safe_click_point(snap, snap.windows[0]) is None
    with pytest.raises(finder.FinderError, match="Control Strip"):
        finder.click_window(SimpleNamespace(vnc=FakeVnc(), snapshot=lambda: snap), snap, snap.windows[0])


# ---- Zero-sized utility window tolerance -----------------------------------


def test_zero_sized_utility_windows_tolerated_while_degenerate_target_rejected():
    # Desktop has structBounds=(0,0,0,0) and valid contentBounds -> NOT degenerate.
    desk = _desktop_win(index=1, active=True)
    util = _win("", index=0, ptr="0xutil", window_class="floating", active=False, bounds=(0, 0, 0, 0))
    snap = _snap([util, desk], front=0)

    assert finder.is_transient_utility_window(snap.windows[0]) is True
    assert finder.is_degenerate_window(snap.windows[1]) is False
    assert finder.is_desktop_front(snap) is True

    # Folder window with zero-sized bounds MUST NOT satisfy front_window_matches.
    bad_folder = _win("Target", index=0, bounds=(100, 100, 100, 100))
    bad_snap = _snap([bad_folder, _desktop_win(index=1, active=False)], front=0)
    assert finder.is_degenerate_window(bad_snap.windows[0]) is True
    assert finder.front_window_matches(bad_snap, title="Target") is False


# ---- Nested folder/volume/app open + RESTORE settle ------------------------


def test_open_path_uses_restore_settle_closes_windows_and_converges_without_post_cmd_o_sleep(tmp_path):
    clock = FakeClock()
    vnc = FakeVnc()

    # Initial state has a restored window + transient zero-sized utility window + Desktop.
    util = _win("", index=0, ptr="0xu", window_class="floating", active=False, bounds=(10, 10, 10, 10))
    restored = _win("SavedFolder", index=1, ptr="0xsaved", active=True, bounds=(60, 60, 300, 260))
    desk_bg = _desktop_win(index=2, active=False)
    desktop_only = _desktop_win(index=0, active=True)
    vol_win = _win("untitled", index=0, ptr="0xvol")
    apps_win = _win("Applications (Mac OS 9)", index=0, ptr="0xapps")
    app_win = _win("SimpleText Document", index=0, ptr="0xst")

    snaps = [
        _snap([util, restored, desk_bg], front=0, ticks=10),          # close_to_desktop sees SavedFolder
        _snap([desktop_only], front=0, ticks=20),                     # after Cmd-W: Desktop front
        _snap([desktop_only], front=0, ticks=30),                     # open_volume precheck
        _snap([desktop_only], front=0, nonce="dispatch300", ticks=30),
        _snap([desktop_only], front=0, ticks=35, owner=_owner("Control Strip Extension")),  # transient CS
        _snap([vol_win, _desktop_win(index=1, active=False)], ticks=40),                    # untitled open!
        _snap([vol_win, _desktop_win(index=1, active=False)], ticks=50),                    # open_folder precheck
        _snap([vol_win, _desktop_win(index=1, active=False)], nonce="dispatch303", ticks=50),
        _snap([util, apps_win, _desktop_win(index=2, active=False)], front=0, ticks=60),    # Apps open (through util!)
        _snap([apps_win, _desktop_win(index=1, active=False)], ticks=70),                   # open_app precheck
        _snap([apps_win, _desktop_win(index=1, active=False)], nonce="dispatch305", ticks=70),
        _snap([app_win], owner=_owner("SimpleText", type_hex="4150504c", sig_hex="74747874"),
              menus=["File", "Edit"], ticks=80),                                            # SimpleText launched!
    ]
    driver = FakeDriver(snaps, clock=clock, vnc=vnc)
    driver._sleep = clock.sleep

    # First open_path with explicit RESTORE settle + select_settle=0.0 to verify zero blind post-Cmd-O sleeps.
    snap_folder = finder.open_path(
        driver,
        ("untitled", "Applications (Mac OS 9)"),
        settle_restore=2.0,
        select_settle=0.0,
        poll=0.25,
        artifacts_dir=tmp_path,
    )
    assert finder.effective_front_window(snap_folder).title == "Applications (Mac OS 9)"
    # Verify RESTORE waited 2.0 s via waits.restore_settle and zero blind post-Cmd-O sleeps occurred.
    assert any(s >= 0.5 for s in clock.sleeps)
    now_before_app = clock.now
    snap_app = finder.open_app(
        driver,
        "SimpleText",
        window_title="SimpleText Document",
        select_settle=0.0,
        poll=0.25,
        artifacts_dir=tmp_path,
        clock=clock,
        sleep=clock.sleep,
    )
    assert snap_app.foreground_process.named("SimpleText")
    assert clock.now == now_before_app  # converged immediately on first post-Cmd-O snapshot!
    assert vnc.events == [
        ("key", "super-w"),
        ("type", "untitled", 0.06),
        ("key", "super-o"),
        ("type", "Applications", 0.06),
        ("key", "super-o"),
        ("type", "SimpleText", 0.06),
        ("key", "super-o"),
    ]
    assert len(driver.wait_for_calls) >= 3


def test_open_item_works_with_session_and_vnc_and_reissues_once_on_timeout(tmp_path):
    clock = FakeClock()
    vnc = FakeVnc()
    desk = _desktop_win(index=0, active=True)
    vol = _win("E2E Apps", index=0, ptr="0xvol")

    # Issue 0: precheck -> Desktop, then 2 polls miss, reissue_check -> Desktop, issue 1 -> E2E Apps!
    snaps = [
        _snap([desk], ticks=10),
        _snap([desk], nonce="dispatch357", ticks=10),
        _snap([desk], ticks=12),
        _snap([desk], ticks=14),
        _snap([desk], ticks=16),
        _snap([desk], ticks=18),
        _snap([desk], nonce="dispatch361", ticks=18),
        _snap([vol, _desktop_win(index=1, active=False)], ticks=25),
    ]

    class FakeSession:
        artifacts_dir = tmp_path

        def verify_lease(self):
            return None

        def is_running(self):
            return True

        def snapshot(self, timeout=5.0):
            return snaps.pop(0) if len(snaps) > 1 else snaps[0]

        def log_text(self):
            return "[UI-AUTH] AF0-LIVE t_ms=10 phase=0 from=0000 to=0000\n"

    result = finder.open_volume(
        FakeSession(),
        "E2E Apps",
        vnc=vnc,
        select_settle=0.1,
        reissue=1,
        reissue_after=0.3,
        timeout=5.0,
        poll=0.2,
        clock=clock,
        sleep=clock.sleep,
    )
    assert result.front_window().title == "E2E Apps"
    assert ("key", "esc") in vnc.events
    assert [e for e in vnc.events if e == ("key", "super-o")] == [("key", "super-o"), ("key", "super-o")]


def test_open_item_captures_failure_bundle_on_timeout(tmp_path):
    clock = FakeClock()
    vnc = FakeVnc()
    desk = _desktop_win(index=0, active=True)
    driver = FakeDriver(
        [_snap([desk], ticks=i) for i in range(1, 20)],
        clock=clock,
        vnc=vnc,
        log_fn=lambda: "[UI-AUTH] AF0-LIVE t_ms=10 phase=0 from=0000 to=0000\n",
    )
    with pytest.raises(finder.FinderOpenError) as caught:
        finder.open_volume(
            driver,
            "MissingVol",
            select_settle=0.0,
            reissue=0,
            timeout=0.5,
            poll=0.2,
            artifacts_dir=tmp_path,
            clock=clock,
            sleep=clock.sleep,
        )
    assert caught.value.bundle is not None
    assert caught.value.bundle.bundle_json_path.is_file()


# ---- Transition-safe quit convergence --------------------------------------


def test_quit_to_finder_rejects_single_spurious_finder_frame_and_requires_consecutive(tmp_path):
    clock = FakeClock()
    vnc = FakeVnc()
    app_win = _win("Speedometer", index=0, ptr="0xsp")
    desk = _desktop_win(index=0, active=True)
    app_snap = _snap([app_win], owner=_owner("Speedometer 4.02"), menus=["File", "Edit"], ticks=10)
    spurious_finder = _snap([desk], owner=_owner("Finder"), ticks=11)

    # Interleaved single spurious Finder frames while Speedometer is still alive -> MUST timeout!
    driver = FakeDriver(
        [app_snap, spurious_finder, app_snap, spurious_finder, app_snap],
        clock=clock,
        vnc=vnc,
        log_fn=lambda: "[UI-AUTH] AF0-LIVE t_ms=10 phase=0 from=0000 to=0000\n",
    )
    with pytest.raises(finder.FinderQuitError) as caught:
        finder.quit_to_finder(
            driver,
            app_name="Speedometer",
            settle_frames=2,
            timeout=1.0,
            poll=0.25,
            artifacts_dir=tmp_path,
            clock=clock,
            sleep=clock.sleep,
        )
    assert caught.value.bundle is not None

    with pytest.raises(ValueError, match="settle_frames must be >= 2"):
        finder.quit_to_finder(driver, settle_frames=1)


def test_quit_to_finder_handles_save_discard_modal_and_converges_on_3_frames(tmp_path):
    clock = FakeClock()
    vnc = FakeVnc()
    save_prompt = _win(
        "",
        index=0,
        ptr="0xdlg",
        window_class="dialog",
        is_dialog=True,
        bounds=(140, 180, 500, 300),
        items=[
            {
                "index": 1,
                "type": "staticText",
                "text": 'Save changes to "Untitled" before closing?',
                "rect": {"left": 160, "top": 195, "right": 480, "bottom": 225},
            },
            {
                "index": 2,
                "type": "button",
                "text": "Save",
                "default": True,
                "enabled": True,
                "actionable": True,
                "rect": {"left": 410, "top": 260, "right": 485, "bottom": 282},
            },
            {
                "index": 3,
                "type": "button",
                "text": "Don't Save",
                "enabled": True,
                "actionable": True,
                "rect": {"left": 160, "top": 260, "right": 250, "bottom": 282},
            },
            {
                "index": 4,
                "type": "button",
                "text": "Cancel",
                "enabled": True,
                "actionable": True,
                "rect": {"left": 320, "top": 260, "right": 395, "bottom": 282},
            },
        ],
    )
    desk = _desktop_win(index=0, active=True)
    snaps = [
        _snap([save_prompt], modal=True, front_dialog_record=True, owner=_owner("SimpleText"), menus=["File"], ticks=10),
        _snap([desk], owner=_owner("Finder"), ticks=20),  # 1 spurious/first
        _snap([_win("SimpleText", index=0)], owner=_owner("SimpleText"), menus=["File"], ticks=25),  # bounce resets streak!
        _snap([desk], owner=_owner("Finder"), ticks=30),
        _snap([desk], owner=_owner("Finder"), ticks=31),
        _snap([desk], owner=_owner("Finder"), ticks=32),
    ]
    menu_hooks: list[str] = []
    driver = FakeDriver(
        snaps,
        clock=clock,
        vnc=vnc,
        log_fn=lambda: "[UI-AUTH] AF0-LIVE t_ms=10 phase=0 from=0000 to=0000\n",
    )

    res = finder.quit_to_finder(
        driver,
        app_name="SimpleText",
        quit_action=lambda _v: menu_hooks.append("File->Quit"),
        save_policy="discard",
        settle_frames=3,
        timeout=5.0,
        poll=0.1,
        artifacts_dir=tmp_path,
        clock=clock,
        sleep=clock.sleep,
    )
    assert menu_hooks == ["File->Quit"]
    assert finder.is_desktop_front(res)
    # Clicked "Don't Save" center (205, 271), NOT "Save" (447, 271)!
    assert vnc.events == [("click", 205, 271)]


def test_quit_to_finder_aborts_immediately_on_dserr_or_unhandled_modal(tmp_path):
    clock = FakeClock()
    vnc = FakeVnc()
    unknown_modal = _win(
        "",
        index=0,
        ptr="0xunk",
        window_class="dialog",
        is_dialog=True,
        bounds=(140, 180, 500, 300),
        items=[
            {"index": 1, "type": "staticText", "text": "Unexpected disk error -49", "rect": {"left": 160, "top": 195, "right": 480, "bottom": 225}},
            {"index": 2, "type": "button", "text": "OK", "default": True, "enabled": True, "actionable": True, "rect": {"left": 410, "top": 260, "right": 485, "bottom": 282}},
        ],
    )
    driver = FakeDriver(
        [_snap([unknown_modal], modal=True, front_dialog_record=True, owner=_owner("SimpleText"), ticks=10)],
        clock=clock,
        vnc=vnc,
        log_fn=lambda: "[UI-AUTH] AF0-LIVE t_ms=10 phase=0 from=0000 to=0000\n",
    )
    with pytest.raises(guards.GuardTrippedError) as caught:
        finder.quit_to_finder(
            driver,
            modal_rules=(modal_alert.KnownModal(name="unrelated", button="OK", text_contains=("Something else",)),),
            timeout=10.0,
            poll=0.25,
            artifacts_dir=tmp_path,
            clock=clock,
            sleep=clock.sleep,
        )
    assert caught.value.primary.guard == "modal_alert"
    assert caught.value.bundle is not None


def test_finder_has_no_blind_time_sleep_calls():
    src_path = E2E_DIR / "sse2e" / "finder.py"
    tree = ast.parse(src_path.read_text(encoding="utf-8"))
    sleep_calls = [
        node
        for node in ast.walk(tree)
        if isinstance(node, ast.Call)
        and isinstance(node.func, ast.Attribute)
        and isinstance(node.func.value, ast.Name)
        and node.func.value.id == "time"
        and node.func.attr == "sleep"
    ]
    assert sleep_calls == []


def test_finder_class_facade_and_quit_reissue_on_dropped_cmd_q(tmp_path):
    clock = FakeClock()
    vnc = FakeVnc()
    app_win = _win("SimpleText", index=0, ptr="0xst")
    desk = _desktop_win(index=0, active=True)
    app_snap = _snap([app_win], owner=_owner("SimpleText"), menus=["File", "Edit"], ticks=10)
    desk_snap = _snap([desk], owner=_owner("Finder"), ticks=20)
    snaps = [
        _snap([desk], ticks=1),
        _snap([desk], nonce="dispatch595", ticks=1),
        _snap([_win("MacHD", index=0)], ticks=2),
        app_snap,
        app_snap,
        desk_snap,
        desk_snap,
    ]
    driver = FakeDriver(snaps, clock=clock, vnc=vnc)
    f = finder.Finder(driver, clock=clock, sleep=clock.sleep, artifacts_dir=tmp_path)
    assert f.open_volume("MacHD", select_settle=0.0).front_window().title == "MacHD"
    res = f.quit_to_finder(
        app_name="SimpleText",
        settle_frames=2,
        reissue_after=0.2,
        max_reissues=1,
        poll=0.2,
        timeout=5.0,
    )
    assert finder.is_desktop_front(res)
    assert vnc.events.count(("key", "super-q")) == 2


# ---- Strict UiDriver-shaped regressions (PR #3553 review) ------------------


class StrictUiDriverFake:
    """Faithful PR-2a UiDriver shape: enforce_guards=True default, .vnc RuntimeError, guard_pipeline."""

    def __init__(
        self,
        snaps: list[uidump.Snapshot | Exception],
        *,
        clock: FakeClock,
        vnc: FakeVnc | None = None,
        session: Any = None,
        guard_pipeline: guards.GuardPipeline | None = None,
        log_fn=None,
        alive=None,
        artifacts_dir: Path | None = None,
    ) -> None:
        self._snaps = list(snaps)
        self._clock = clock
        self._vnc = vnc
        self.session = session
        self.guard_pipeline = guard_pipeline if guard_pipeline is not None else guards.default_pipeline()
        self._explicit_log_fn = log_fn
        self._explicit_alive = alive
        self.artifacts_dir = artifacts_dir
        self.driver_actions: list[tuple[Any, ...]] = []
        self.wait_for_calls: list[tuple[str, bool | None]] = []
        self.captured_failures: list[tuple[str, str]] = []

    def _vnc_or_none(self):
        return self._vnc

    @property
    def vnc(self):
        if self._vnc is not None:
            return self._vnc
        raise RuntimeError("UiDriver has no VNC client configured")

    @property
    def _log_fn(self):
        return self._explicit_log_fn

    @property
    def alive(self):
        return self._explicit_alive

    def snapshot(self, *, timeout: float = 5.0, enforce_guards: bool = True) -> uidump.Snapshot:
        del timeout
        if not self._snaps:
            raise AssertionError("ran out of scripted snapshots")
        item = self._snaps.pop(0) if len(self._snaps) > 1 else self._snaps[0]
        if isinstance(item, Exception):
            raise item
        if enforce_guards:
            ctx = guards.GuardContext(
                step="snapshot",
                snapshot=item,
                log_text=self._explicit_log_fn() if self._explicit_log_fn else None,
                artifacts_dir=self.artifacts_dir,
                session=self.session,
                vnc=self._vnc_or_none(),
            )
            self.guard_pipeline.enforce(ctx, capture_bundle=self.artifacts_dir is not None, bundle_dir=self.artifacts_dir)
        return item

    def _raw_snapshot(self, *, timeout: float = 5.0) -> uidump.Snapshot:
        return self.snapshot(timeout=timeout, enforce_guards=False)

    def wait_for(
        self,
        predicate,
        *,
        step: str = "wait_for",
        timeout: float = 30.0,
        poll: float = 0.25,
        snapshot_timeout: float = 5.0,
        guards_pipeline=None,
        capture_bundle_on_failure: bool | None = None,
        clock=None,
        sleep=None,
    ) -> uidump.Snapshot:
        self.wait_for_calls.append((step, capture_bundle_on_failure))
        effective = guards_pipeline if guards_pipeline is not None else self.guard_pipeline
        should_bundle = (self.artifacts_dir is not None) if capture_bundle_on_failure is None else capture_bundle_on_failure
        return waits.wait_for_snapshot(
            self._raw_snapshot,
            predicate,
            step=step,
            timeout=timeout,
            poll=poll,
            snapshot_timeout=snapshot_timeout,
            guards_pipeline=effective,
            session=self.session,
            alive=self.alive,
            log_fn=self._log_fn,
            artifacts_dir=self.artifacts_dir,
            capture_bundle_on_failure=should_bundle,
            clock=clock or self._clock,
            sleep=sleep or self._clock.sleep,
        )

    def key(self, name: str) -> None:
        self.driver_actions.append(("driver.key", name))
        self.vnc.key(name)

    def type_text(self, text: str, *, delay: float = 0.0) -> None:
        self.driver_actions.append(("driver.type", text, delay))
        self.vnc.type_text(text, delay=delay)

    def click(self, x: int, y: int, *, settle: float = 0.2, snapshot: uidump.Snapshot | None = None) -> None:
        self.driver_actions.append(("driver.click", x, y))
        if snapshot is not None:
            uidump.sync_guest_geometry(self.vnc, snapshot)
        self.vnc.click(x, y, settle=settle)

    def capture_failure(self, step: str, reason: str, **_kw) -> None:
        self.captured_failures.append((step, reason))


def test_quit_to_finder_with_strict_uidriver_enforce_guards_and_driver_hooks(tmp_path):
    clock = FakeClock()
    vnc = FakeVnc()
    save_prompt = _win(
        "",
        index=0,
        ptr="0xdlg",
        window_class="dialog",
        is_dialog=True,
        bounds=(140, 180, 500, 300),
        items=[
            {"index": 1, "type": "staticText", "text": 'Save changes to "Doc"?', "rect": {"left": 160, "top": 195, "right": 480, "bottom": 225}},
            {"index": 2, "type": "button", "text": "Save", "default": True, "enabled": True, "actionable": True, "rect": {"left": 410, "top": 260, "right": 485, "bottom": 282}},
            {"index": 3, "type": "button", "text": "Don't Save", "enabled": True, "actionable": True, "rect": {"left": 160, "top": 260, "right": 250, "bottom": 282}},
        ],
    )
    desk = _desktop_win(index=0, active=True)
    snaps = [
        _snap([save_prompt], modal=True, front_dialog_record=True, owner=_owner("SimpleText"), menus=["File"], ticks=10),
        _snap([desk], owner=_owner("Finder"), ticks=20),
        _snap([desk], owner=_owner("Finder"), ticks=21),
    ]
    seen_targets: list[Any] = []
    driver = StrictUiDriverFake(
        snaps,
        clock=clock,
        vnc=vnc,
        log_fn=lambda: "[UI-AUTH] AF0-LIVE t_ms=10 phase=0 from=0000 to=0000\n",
        alive=lambda: True,
        artifacts_dir=tmp_path,
    )
    res = finder.quit_to_finder(
        driver,
        app_name="SimpleText",
        quit_action=lambda d: seen_targets.append(d),
        save_policy="discard",
        settle_frames=2,
        timeout=5.0,
        poll=0.1,
        clock=clock,
        sleep=clock.sleep,
    )
    assert finder.is_desktop_front(res)
    assert seen_targets == [driver]
    assert driver.driver_actions == [("driver.click", 205, 271)]


def test_restore_settle_works_with_snapshot_only_strict_uidriver_without_vnc(tmp_path):
    clock = FakeClock()
    seen_guard_calls = 0

    def _custom_guard(ctx: guards.GuardContext):
        nonlocal seen_guard_calls
        seen_guard_calls += 1
        assert ctx.vnc is None
        return []

    driver = StrictUiDriverFake(
        [_snap([_desktop_win()], ticks=1)],
        clock=clock,
        vnc=None,
        guard_pipeline=guards.GuardPipeline([_custom_guard]),
        log_fn=lambda: "[READY]\n",
        alive=lambda: True,
        artifacts_dir=tmp_path,
    )
    receipt = finder.restore_settle(driver, 1.0, poll=0.5, clock=clock, sleep=clock.sleep)
    assert receipt.seconds == 1.0
    assert seen_guard_calls >= 1


def test_quit_to_finder_tolerates_transient_zero_button_progress_modal(tmp_path):
    clock = FakeClock()
    vnc = FakeVnc()
    progress_dlg = _win(
        "Quitting",
        index=0,
        ptr="0xprog",
        window_class="dialog",
        is_dialog=True,
        bounds=(160, 180, 480, 260),
        items=[
            {"index": 1, "type": "staticText", "text": "Saving preferences...", "rect": {"left": 180, "top": 200, "right": 460, "bottom": 225}},
        ],
    )
    desk = _desktop_win(index=0, active=True)
    snaps = [
        _snap([progress_dlg], modal=True, front_dialog_record=True, owner=_owner("SimpleText"), ticks=10),
        _snap([progress_dlg], modal=True, front_dialog_record=True, owner=_owner("SimpleText"), ticks=11),
        _snap([desk], owner=_owner("Finder"), ticks=20),
        _snap([desk], owner=_owner("Finder"), ticks=21),
    ]
    driver = StrictUiDriverFake(snaps, clock=clock, vnc=vnc, artifacts_dir=tmp_path)
    res = finder.quit_to_finder(
        driver,
        app_name="SimpleText",
        settle_frames=2,
        timeout=5.0,
        poll=0.1,
        clock=clock,
        sleep=clock.sleep,
    )
    assert finder.is_desktop_front(res)
    # Only the initial Cmd-Q was issued; did not crash on 0-button progress modal.
    assert driver.driver_actions == [("driver.key", "super-q")]


def test_close_to_desktop_preserves_standalone_snapshot_source_for_focus():
    # Coexistence supplies a console and callback without a driver or session.
    snap = _snap([_desktop_win()])
    console = FakeVnc()
    result = finder.close_to_desktop(
        None, snapshot_fn=lambda **kwargs: snap, vnc=console, focus_desktop=True,
    )
    assert result is snap
    assert console.geometry == (640, 480)
    assert console.events == [("click", *finder.safe_click_point(snap, snap.windows[0]))]


def test_finder_click_window_standalone_and_with_strict_driver():
    low_win = _win("Folder", index=0, bounds=(40, 40, 300, 240))
    desk = _desktop_win(index=1, active=False)
    snap = _snap([low_win, desk], screen=(640, 480))

    vnc1 = FakeVnc()
    f1 = finder.Finder(snapshot_fn=lambda: snap, vnc=vnc1)
    pt1 = f1.click_window(snap, snap.windows[0])
    assert pt1 == (170, 140)
    assert vnc1.events == [("click", 170, 140)]

    vnc2 = FakeVnc()
    driver = StrictUiDriverFake([snap], clock=FakeClock(), vnc=vnc2)
    f2 = finder.Finder(driver)
    pt2 = f2.click_window(snap, snap.windows[0])
    assert pt2 == (170, 140)
    assert driver.driver_actions == [("driver.click", 170, 140)]


def test_open_item_skips_failure_bundle_on_non_final_retry(tmp_path):
    clock = FakeClock()
    vnc = FakeVnc()
    desk = _desktop_win(index=0, active=True)
    vol = _win("WorkVol", index=0, ptr="0xvol")
    snaps = [
        _snap([desk], ticks=1),   # precheck
        _snap([desk], nonce="dispatch869", ticks=1),
        _snap([desk], ticks=2),   # attempt 0 poll
        _snap([desk], ticks=3),   # attempt 0 poll -> times out
        _snap([desk], ticks=4),   # reissue_check
        _snap([desk], nonce="dispatch872", ticks=4),
        _snap([vol, _desktop_win(index=1, active=False)], ticks=5),  # attempt 1 succeeds
    ]
    driver = StrictUiDriverFake(snaps, clock=clock, vnc=vnc, artifacts_dir=tmp_path)
    res = finder.open_volume(
        driver,
        "WorkVol",
        select_settle=0.0,
        reissue=1,
        reissue_after=0.3,
        timeout=5.0,
        poll=0.2,
        artifacts_dir=tmp_path,
        clock=clock,
        sleep=clock.sleep,
    )
    assert res.front_window().title == "WorkVol"
    # Non-final attempt (step="finder_open_WorkVol") passed capture_bundle_on_failure=False.
    open_calls = [(s, b) for s, b in driver.wait_for_calls if s == "finder_open_WorkVol"]
    assert open_calls == [("finder_open_WorkVol", False), ("finder_open_WorkVol", True)]
    assert driver.captured_failures == []
    assert not (tmp_path / "failure-bundles").exists()


def test_quit_to_finder_tolerates_transient_snapshot_unavailable_and_checks_dserr(tmp_path):
    clock = FakeClock()
    vnc = FakeVnc()
    desk = _desktop_win(index=0, active=True)
    snaps: list[Any] = [
        uidump.SnapshotUnavailable("guest-read-refused"),
        _snap([desk], owner=_owner("Finder"), ticks=20),
        _snap([desk], owner=_owner("Finder"), ticks=21),
    ]
    driver = StrictUiDriverFake(
        snaps,
        clock=clock,
        vnc=vnc,
        log_fn=lambda: "[UI-AUTH] AF0-LIVE t_ms=10 phase=0 from=0000 to=0000\n",
        alive=lambda: True,
        artifacts_dir=tmp_path,
    )
    res = finder.quit_to_finder(
        driver,
        app_name="SimpleText",
        settle_frames=2,
        timeout=5.0,
        poll=0.1,
        clock=clock,
        sleep=clock.sleep,
    )
    assert finder.is_desktop_front(res)

    # DSErrGuard still trips immediately if $AF0 becomes nonzero during SnapshotUnavailable.
    clock2 = FakeClock()
    driver2 = StrictUiDriverFake(
        [uidump.SnapshotUnavailable("guest-read-refused")],
        clock=clock2,
        vnc=FakeVnc(),
        log_fn=lambda: "[UI-AUTH] AF0-LIVE t_ms=10 phase=1 from=0000 to=000a\n",
        alive=lambda: True,
        artifacts_dir=tmp_path,
    )
    with pytest.raises(guards.GuardTrippedError) as caught:
        finder.quit_to_finder(
            driver2,
            app_name="SimpleText",
            timeout=10.0,
            poll=0.1,
            clock=clock2,
            sleep=clock2.sleep,
        )
    assert caught.value.primary.guard == "dserr"
    assert clock2.now == 0.0


def test_finder_wait_for_snapshot_forwards_driver_vnc_to_bundle(tmp_path):
    class SessionWithoutVnc:
        artifacts_dir = tmp_path

        def verify_lease(self):
            return None

        def is_running(self):
            return True

        def log_text(self):
            return "[UI-AUTH] AF0-LIVE t_ms=10 phase=0 from=0000 to=0000\n"

    clock = FakeClock()
    desk = _desktop_win(index=0, active=True)
    snap = _snap([desk], owner=_owner("Finder"), ticks=10)
    f = finder.Finder(
        SessionWithoutVnc(),
        vnc=FakeVnc(),
        snapshot_fn=lambda timeout=5.0: snap,
        artifacts_dir=tmp_path,
        clock=clock,
        sleep=clock.sleep,
    )
    with pytest.raises(finder.FinderOpenError) as caught:
        f.open_volume(
            "MissingVol",
            select_settle=0.0,
            reissue=0,
            timeout=0.5,
            poll=0.2,
        )
    assert caught.value.bundle is not None
    assert (caught.value.bundle.bundle_dir / "screenshot.png").is_file()


def test_quit_to_finder_allows_open_launch_folder_when_owner_authenticated(tmp_path):
    clock = FakeClock()
    vnc = FakeVnc()
    desk = _desktop_win(index=1, active=False)
    folder = _win("Audion 3.0.2", index=0, ptr="0xfold")
    app_win = _win("Audion 3", index=0, ptr="0xaud")
    app_snap = _snap([app_win], owner=_owner("Audion 3"), menus=["File", "Tools"], ticks=10)
    finder_with_folder = _snap([folder, desk], owner=_owner("Finder"), ticks=15)

    drv = FakeDriver([app_snap, finder_with_folder, finder_with_folder], clock=clock, vnc=vnc)
    settled = finder.quit_to_finder(
        drv,
        app_name="Audion 3",
        settle_frames=2,
        poll=0.1,
        timeout=2.0,
        clock=clock,
        sleep=clock.sleep,
    )
    assert settled.front_window().title == "Audion 3.0.2"

    # Explicit avoid_titles remains unconditional even when Finder is authenticated.
    drv_avoid = FakeDriver([finder_with_folder], clock=FakeClock(), vnc=FakeVnc())
    with pytest.raises(finder.FinderQuitError):
        finder.quit_to_finder(
            drv_avoid,
            app_name="Audion 3",
            avoid_titles=("Audion 3.0.2",),
            settle_frames=2,
            poll=0.1,
            timeout=0.4,
            artifacts_dir=tmp_path,
            clock=drv_avoid._clock,
            sleep=drv_avoid._clock.sleep,
        )

    # Unqualified Backend A snapshot (owner=None) keeps app_name substring protection unless
    # ignore_titles opts out explicitly.
    unqualified = _snap([folder, desk], ticks=20)
    unqualified.foreground_process = None
    drv_unqual = FakeDriver([unqualified], clock=FakeClock(), vnc=FakeVnc())
    with pytest.raises(finder.FinderQuitError):
        finder.quit_to_finder(
            drv_unqual,
            app_name="Audion 3",
            settle_frames=2,
            poll=0.1,
            timeout=0.4,
            clock=drv_unqual._clock,
            sleep=drv_unqual._clock.sleep,
        )

    drv_ignored = FakeDriver([unqualified, unqualified], clock=FakeClock(), vnc=FakeVnc())
    res_ignored = finder.quit_to_finder(
        drv_ignored,
        app_name="Audion 3",
        ignore_titles=("Audion 3.0.2",),
        settle_frames=2,
        poll=0.1,
        timeout=2.0,
        clock=drv_ignored._clock,
        sleep=drv_ignored._clock.sleep,
    )
    assert res_ignored.front_window().title == "Audion 3.0.2"


def test_open_item_recovers_from_late_spatial_restore_before_reissue(tmp_path):
    clock = FakeClock()
    vnc = FakeVnc()
    desk = _desktop_win(index=0, active=True)
    desk_bg = _desktop_win(index=1, active=False)
    restore_doc = _win("Documents", index=0, ptr="0xrestore")
    target_vol = _win("Audion 3.0.2", index=0, ptr="0xaudfold")

    snaps = [
        _snap([desk], ticks=1),                # precheck -> Desktop
        _snap([desk], nonce="dispatch1058", ticks=1),
        _snap([desk], ticks=2),                # attempt 0 poll
        _snap([restore_doc, desk_bg], ticks=3),  # late spatial RESTORE blocks attempt 0 -> timeout
        _snap([restore_doc, desk_bg], ticks=4),  # reissue_check sees Finder document -> close_to_desktop
        _snap([restore_doc, desk_bg], ticks=5),  # close_to_desktop initial snapshot -> sends Cmd-W
        _snap([desk], ticks=6),                # close_to_desktop converged to Desktop
        _snap([desk], nonce="dispatch1063", ticks=6),
        _snap([target_vol, desk_bg], ticks=7),   # reissue Cmd-O succeeds
    ]
    drv = FakeDriver(snaps, clock=clock, vnc=vnc)
    opened = finder.open_item(
        drv,
        "Audion 3.0.2",
        parent_title="Desktop",
        select_settle=0.0,
        reissue=1,
        reissue_after=0.3,
        timeout=5.0,
        poll=0.2,
        artifacts_dir=tmp_path,
        clock=clock,
        sleep=clock.sleep,
    )
    assert opened.front_window().title == "Audion 3.0.2"
    assert ("key", "super-w") in vnc.events
    assert ("key", "esc") in vnc.events
    assert vnc.events.count(("key", "super-o")) == 2

    # If deadline has already expired when RESTORE doc appears, never send Cmd-W after deadline.
    vnc_expired = FakeVnc()
    clock_expired = FakeClock()

    class _ExpiringOnCheckDriver(FakeDriver):
        def wait_for(
            self,
            predicate,
            *,
            step: str = "wait",
            timeout: float = 10.0,
            poll: float = 0.25,
            snapshot_timeout: float = 5.0,
            guards_pipeline=None,
            clock=None,
            sleep=None,
        ) -> uidump.Snapshot:
            out = super().wait_for(
                predicate,
                step=step,
                timeout=timeout,
                poll=poll,
                snapshot_timeout=snapshot_timeout,
                guards_pipeline=guards_pipeline,
                clock=clock,
                sleep=sleep,
            )
            if step.endswith("_reissue_check"):
                clock_expired.now = 100.0
            return out

    drv_expired = _ExpiringOnCheckDriver(
        [
            _snap([desk], ticks=1),
            _snap([restore_doc, desk_bg], ticks=2),
            _snap([restore_doc, desk_bg], ticks=3),
            _snap([restore_doc, desk_bg], ticks=4),
        ],
        clock=clock_expired,
        vnc=vnc_expired,
    )
    with pytest.raises(finder.FinderOpenError) as expired_err:
        finder.open_item(
            drv_expired,
            "Audion 3.0.2",
            parent_title="Desktop",
            select_settle=0.0,
            reissue=1,
            reissue_after=0.3,
            timeout=1.0,
            poll=0.2,
            artifacts_dir=tmp_path / "expired",
            clock=clock_expired,
            sleep=clock_expired.sleep,
        )
    assert expired_err.value.bundle is not None
    assert ("key", "super-w") not in vnc_expired.events

    # If close_to_desktop itself times out closing RESTORE doc, wrap into FinderOpenError + bundle.
    clock_fail = FakeClock()
    vnc_fail = FakeVnc()
    drv_fail = FakeDriver(
        [
            _snap([desk], ticks=1),
            _snap([restore_doc, desk_bg], ticks=2),
            _snap([restore_doc, desk_bg], ticks=3),
            _snap([restore_doc, desk_bg], ticks=4),
            _snap([restore_doc, desk_bg], ticks=5),
        ],
        clock=clock_fail,
        vnc=vnc_fail,
    )
    with pytest.raises(finder.FinderOpenError) as close_fail_err:
        finder.open_item(
            drv_fail,
            "Audion 3.0.2",
            parent_title="Desktop",
            select_settle=0.0,
            reissue=1,
            reissue_after=0.3,
            timeout=1.2,
            poll=0.2,
            artifacts_dir=tmp_path / "closefail",
            clock=clock_fail,
            sleep=clock_fail.sleep,
        )
    assert close_fail_err.value.bundle is not None


def test_quit_to_finder_qualified_enforces_foreground_scope_and_gate(tmp_path):
    desk = _desktop_win(index=0, active=True)
    snap_ok = _snap([desk], ticks=10)

    class QualifiedSession:
        def __init__(self, extra_env):
            self.extra_env = dict(extra_env)

        def is_running(self):
            return True

        def log_text(self):
            return ""

    drv_plain = FakeDriver([snap_ok, snap_ok, snap_ok], clock=FakeClock(), vnc=FakeVnc())
    with pytest.raises(ValueError, match="foreground_snapshots"):
        finder.quit_to_finder(
            drv_plain,
            session=QualifiedSession({"NS_UI_FOREGROUND_SNAPSHOT": "1"}),
            qualified=True,
            settle_frames=3,
            clock=drv_plain._clock,
            sleep=drv_plain._clock.sleep,
        )

    drv_bad_env = FakeDriver([snap_ok, snap_ok, snap_ok], clock=FakeClock(), vnc=FakeVnc())
    with uidump.foreground_snapshots(), pytest.raises(ValueError, match="NS_UI_FOREGROUND_SNAPSHOT"):
        finder.quit_to_finder(
            drv_bad_env,
            session=QualifiedSession({}),
            qualified=True,
            settle_frames=3,
            clock=drv_bad_env._clock,
            sleep=drv_bad_env._clock.sleep,
        )

    drv_good = FakeDriver([snap_ok, snap_ok, snap_ok], clock=FakeClock(), vnc=FakeVnc())
    with uidump.foreground_snapshots():
        settled = finder.quit_to_finder(
            drv_good,
            session=QualifiedSession({"NS_UI_FOREGROUND_SNAPSHOT": "1"}),
            qualified=True,
            settle_frames=3,
            clock=drv_good._clock,
            sleep=drv_good._clock.sleep,
        )
    assert settled.front_window().title == "Desktop"

    drv_fg = FakeDriver([snap_ok, snap_ok, snap_ok], clock=FakeClock(), vnc=FakeVnc())
    drv_fg._foreground_qualified = True
    settled_fg = finder.quit_to_finder(
        drv_fg,
        session=QualifiedSession({"NS_UI_FOREGROUND_SNAPSHOT": "1"}),
        qualified=True,
        settle_frames=3,
        clock=drv_fg._clock,
        sleep=drv_fg._clock.sleep,
    )
    assert settled_fg.front_window().title == "Desktop"


@pytest.mark.parametrize("change", ["process", "window", "dialog", "replay", "late"])
def test_open_stops_if_typing_context_changes(change, tmp_path):
    clock = FakeClock()
    vnc = FakeVnc()
    parent = _win("Parent", index=0, ptr="a")
    after = _snap([parent], ticks=2)
    if change == "process":
        after.foreground_process = _owner("SimpleText")
    if change == "window":
        after = _snap([dict(parent, ptr="b")], ticks=2)
    if change == "dialog":
        after = _snap([parent], ticks=2, front_dialog_record=True)
    if change == "replay":
        after = _snap([parent], ticks=1)
    driver = FakeDriver([_snap([parent], ticks=1), after], clock=clock, vnc=vnc)
    with pytest.raises(finder.FinderOpenError, match="refused"):
        finder.open_item(driver, "Child", parent_title="Parent", artifacts_dir=tmp_path,
                         clock=clock, sleep=clock.sleep, timeout=1,
                         select_settle=2 if change == "late" else 0)
    assert vnc.events == [("type", "Child", 0.06)]


def test_reopen_cannot_score_unchanged_front(tmp_path):
    clock = FakeClock()
    parent = _win("Same", index=0, ptr="0x1")
    driver = FakeDriver([_snap([parent], ticks=i) for i in range(5)], clock=clock)
    with pytest.raises(finder.FinderOpenError):
        finder.open_item(driver, "Same", reopen=True, select_settle=0, reissue=0,
                         artifacts_dir=tmp_path, timeout=1, clock=clock, sleep=clock.sleep)
    assert ("key", "super-o") in driver.vnc.events


def test_wrong_owner_with_matching_title_is_not_launch(tmp_path):
    clock = FakeClock()
    desk = _desktop_win()
    wrong = _snap([_win("untitled", index=0)], owner=_owner("Wrong"), ticks=3)
    driver = FakeDriver([_snap([desk], ticks=1), _snap([desk], ticks=2), wrong], clock=clock)
    with pytest.raises(finder.FinderOpenError):
        finder.open_app(driver, "SimpleText", window_title="untitled", select_settle=0,
                        artifacts_dir=tmp_path, timeout=1, clock=clock, sleep=clock.sleep)


def test_refuse_missing_or_ambiguous_dispatch_context():
    assert finder._focus_token(_snap([_desktop_win(active=False)])) is None
    assert finder._focus_token(_snap([_desktop_win()], front=-1)) is None
    assert finder._focus_token(_snap([dict(_desktop_win(), ptr="0x0000")])) is None
    snap = _snap([_desktop_win()])
    del snap.raw["modalActive"]
    assert finder._focus_token(snap) is None


def test_blank_utility_needs_fresh_original_parent_before_open(tmp_path):
    clock = FakeClock()
    parent = _win("Apps", index=0, ptr="0x1")
    transient = _win("", index=0, bounds=(0, 0, 0, 0))
    driver = FakeDriver([
        _snap([parent], ticks=1),
        _snap([transient], ticks=2, owner=_owner("Control Strip Extension")),
        _snap([parent], ticks=3),
        _snap([_win("Folder", index=0, ptr="0x2")], ticks=4),
    ], clock=clock)
    finder.open_item(driver, "Folder", parent_title="Apps", select_settle=0, reissue=0,
                     artifacts_dir=tmp_path, timeout=1, clock=clock, sleep=clock.sleep)
    assert driver.vnc.events == [("type", "Folder", 0.06), ("key", "super-o")]


@pytest.mark.parametrize("event,menus", [
    ("SimpleText", ["File", "Special"]),
    ("Finder", ["File", "Edit"]),
    ("Wrong", ["File", "Edit"]),
    (None, ["File", "Edit"]),
])
@pytest.mark.parametrize("title", [{"window_title": "untitled"}, {"title_contains": "untit"}])
def test_unqualified_matching_title_needs_fresh_app_evidence(tmp_path, event, menus, title):
    clock = FakeClock()
    parent = _win("Applications", ptr="0x1")
    candidate = _snap([_win("untitled", ptr="0x3")], ticks=3, menus=menus)
    candidate.foreground_process = None
    log = ["[APP] frontApp='SimpleText' modal=0 win=0x3 title='untitled' ticks=1"]
    driver = FakeDriver([_snap([parent], ticks=1), _snap([parent], ticks=2), candidate],
                        clock=clock, log_fn=lambda: "\n".join(log))

    def key(name):
        assert name == "super-o"
        if event:
            log.append(f"[APP] frontApp='{event}' modal=0 win=0x3 title='untitled' ticks=3")

    driver.vnc.key = key
    with pytest.raises(finder.FinderOpenError):
        finder.open_app(driver, "SimpleText", parent_title="Applications", **title,
                        select_settle=0, artifacts_dir=tmp_path, timeout=1,
                        clock=clock, sleep=clock.sleep)


@pytest.mark.parametrize("title", [{}, {"window_title": "untitled"}, {"title_contains": "untit"}])
def test_new_document_can_share_boot_volume_title(tmp_path, title):
    clock = FakeClock()
    parent = _win("Applications", ptr="0x1")
    volume = _win("untitled", index=1, active=False, ptr="0x2")
    document = _win("untitled", ptr="0x3")
    log = []
    driver = FakeDriver([
        _snap([parent, volume], ticks=1), _snap([parent, volume], ticks=2),
        _snap([document], ticks=3, menus=["File", "Edit"]),
    ], clock=clock, log_fn=lambda: "\n".join(log))
    for sample in driver._snaps:
        sample.foreground_process = None
    def key(name):
        assert name == "super-o"
        log.append("[APP] frontApp='SimpleText' modal=0 win=0x3 title='untitled' ticks=3")
    driver.vnc.key = key
    result = finder.open_app(driver, "SimpleText", parent_title="Applications", **title,
                             select_settle=0, artifacts_dir=tmp_path, timeout=1,
                             clock=clock, sleep=clock.sleep)
    assert result.front_window()._d["ptr"] == "0x3"


def test_dispatch_binds_prior_window_identity_before_clear():
    parent = _win("Control Panels", ptr="0x1")
    driver = FakeDriver([_snap([parent], ticks=1)], clock=FakeClock())
    with pytest.raises(finder.FinderOpenError, match="parent changed"):
        finder.dispatch_open(driver, "Memory", parent_title="Control Panels", parent_ptr="0x2")
    assert driver.vnc.events == []


def test_dispatch_reads_cursor_after_confirming_same_parent():
    parent = _win("Control Panels", ptr="0x1")
    driver = FakeDriver([_snap([parent], ticks=t) for t in (1, 2)], clock=FakeClock())
    cursor = finder.dispatch_open(
        driver, "Memory", parent_title="Control Panels", parent_ptr="0x1",
        cursor=lambda: len(driver.vnc.events), select_settle=0,
    )
    assert cursor == 2
    assert driver.vnc.events == [("key", "esc"), ("type", "Memory", 0.06), ("key", "super-o")]
