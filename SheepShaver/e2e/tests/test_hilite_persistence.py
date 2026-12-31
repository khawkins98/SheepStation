"""Offline tests for run_hilite_persistence (#2681 S4): pure verdicts, launch argv, and the
converging popup selection against a fake guest. Nothing boots."""
import argparse
import fcntl
import json
import os
from pathlib import Path
from types import SimpleNamespace

import pytest

import run_hilite_persistence as hp
from sse2e import hilite, native_nvram, uidump

# Fake per-index colours for the 10-item 9.2.2 list (Azul..Gray, Other…); values invented.
RGB = {i: f"{i:04x}" * 3 for i in range(1, 10)}
RGB[10] = "000000000000"
TAB = {"left": 92, "top": 101, "right": 546, "bottom": 371}


def _rect(left, top, right, bottom):
    return {"left": left, "top": top, "right": right, "bottom": bottom}


def _control(index, rect, value, lo, hi, visible, **extra):
    return {"index": index, "type": "control", "rect": rect, "value": value,
            "liveState": "live", "hidden": not visible,
            "popup": {"state": "unavailable", "reason": "selected-title-mismatch"},
            "live": {"source": "ControlRecord", "rect": rect, "visible": visible,
                     "value": value, "min": lo, "max": hi}, **extra}


def snap(selected=5, rgb="0005" * 3, title="Appearance", visible=True, dserr="0000",
         count=10, tab=TAB, inventory=None):
    """A 9.2.2-shaped Appearance snapshot: every pane's controls listed, the Highlight popup
    found by measured geometry (discover2, 2026-10-30), its inventory refused."""
    pane = _rect(tab["left"] + 116, tab["top"] + 59, tab["left"] + 296, tab["top"] + 79)
    items = [_control(5, tab, 0, 0, 0, False), _control(40, tab, 0, 0, 0, True),
             _control(48, _rect(208, 119, 388, 139), 1, 0, 1, visible),      # Appearance:
             _control(45, pane, selected, 1, count, visible),                # Highlight Color:
             _control(42, _rect(208, 201, 388, 221), 9, 0, 21, visible)]     # Variation:
    if inventory is not None:
        items.append({"index": 99, "type": "popupMenu", "text": "Highlight Color:",
                      "rect": pane, "popup": inventory})
    data = {"sysVersion": "9.2.2", "frontWindowIndex": 0, "ticks": 100,
            "screen": {"width": 640, "height": 480},
            "dserrCode": {"status": "readable", "valueHex": dserr},
            "windows": [{"index": 0, "title": title, "visible": True, "active": True,
                         "contentBounds": _rect(87, 66, 551, 376),
                         "structBounds": _rect(86, 45, 552, 377), "items": items}]}
    if rgb is not None:
        data["hiliteRGB"] = {"status": "readable", "valueHex": rgb}
    return uidump.Snapshot(data)


# ------------------------------------------------------------------- pure helpers

def test_rgb_hex_and_reading_are_passive_copies():
    assert hp.rgb_hex((0xcccc, 0xcccc, 0xffff)) == "ccccccccffff"
    assert hp.rgb_hex(None) is None
    r = hp.reading(snap(rgb="000000000000"), "initial")
    assert (r["hiliteRGB"], r["dserr"], r["front"]) == ("000000000000", "0000", "Appearance")
    assert hp.reading(snap(rgb=None), "x")["hiliteRGB"] is None   # unavailable is never black


def test_dserr_error_ignores_clean_and_initialisation_but_not_unread_codes():
    assert not hp.dserr_error("0000") and not hp.dserr_error("ffff") and not hp.dserr_error(None)
    assert hp.dserr_error("000a") and hp.dserr_error("0002")


def test_find_highlight_popup_by_measured_geometry():
    popup = hp.find_highlight_popup(snap(selected=10, count=10))
    assert (popup.selected, popup.count, popup.visible, popup.source) == (10, 10, True, "geometry")
    assert popup.item.rect.left == 208 and popup.label(3) == "Green"   # reviewed 9.2.2 frame
    assert popup.label(10) == "Other…"
    # The pinned names apply only to a popup with exactly that many items.
    assert hp.find_highlight_popup(snap(count=6)).label(3) == "#3"
    assert hp.find_highlight_popup(snap(visible=False)).visible is False
    assert hp.find_highlight_popup(snap(title="Control Panels")) is None


def test_find_highlight_popup_follows_a_moved_window_and_refuses_other_layouts():
    moved = {"left": 12, "top": 81, "right": 466, "bottom": 351}
    assert hp.find_highlight_popup(snap(tab=moved)).item.rect.left == 128
    two_tabs = snap()
    two_tabs.windows[0].items.append(uidump.Item(_control(77, _rect(0, 0, 500, 300), 0, 0, 0, True)))
    assert hp.find_highlight_popup(two_tabs) is None


def test_find_highlight_popup_ignores_outer_tab_widget_when_all_controls_listed():
    """#371 raised kMaxWindowItems from 64 to 255, exposing the outer 1..6 tab widget (#72)."""
    with_outer = snap()
    with_outer.windows[0].items.append(
        uidump.Item(_control(72, _rect(86, 76, 552, 377), 1, 1, 6, True))
    )
    popup = hp.find_highlight_popup(with_outer)
    assert popup is not None and popup.item.rect.left == 208 and popup.source == "geometry"
    with_outer.windows[0].items.append(
        uidump.Item(_control(77, _rect(0, 0, 500, 300), 0, 0, 0, True))
    )
    assert hp.find_highlight_popup(with_outer) is None


def test_find_highlight_popup_prefers_an_authenticated_inventory():
    inv = {"state": "available", "menuID": 7, "selectedIndex": 2, "selectedLabel": "Blue",
           "items": [{"index": 1, "label": "Black & White", "enabled": True},
                     {"index": 2, "label": "Blue", "enabled": True}]}
    popup = hp.find_highlight_popup(snap(inventory=inv))
    assert popup.source == "inventory" and popup.labels == ["Black & White", "Blue"]
    assert hp.resolve_color(popup, "Black & White") == 1


def test_find_highlight_popup_reads_an_untitled_inventory():
    """Live 9.2.2 since #343: the menu is read, but the control still has no title."""
    data = snap(selected=2, count=3).raw
    item = next(i for i in data["windows"][0]["items"] if i["index"] == 45)
    item.update(type="popupMenu", popup={
        "state": "available", "menuID": 2203, "selectedIndex": 2, "selectedLabel": "Two",
        "items": [{"index": i, "label": n, "enabled": True}
                  for i, n in enumerate(("One", "Two", "Three"), 1)]})
    popup = hp.find_highlight_popup(uidump.Snapshot(data))
    assert (popup.selected, popup.count, popup.source) == (2, 3, "geometry")
    assert popup.labels == ["One", "Two", "Three"]


def test_resolve_color_by_index_or_known_name():
    popup = hp.find_highlight_popup(snap(count=10))
    assert hp.resolve_color(popup, "3") == 3 and hp.resolve_color(popup, "Purple") == 6
    for bad in ("11", "0", "Gold", "10", "Other…"):   # Other… would open the Color Picker
        with pytest.raises(ValueError):
            hp.resolve_color(popup, bad)


def test_plan_popup_drag_counts_rows_from_current_selection():
    assert hp.plan_popup_drag(10, 1, row_height=16) == -144   # Azul from Other…, measured
    assert hp.plan_popup_drag(5, 6, row_height=16) == 16
    assert hp.plan_popup_drag(5, 3, row_height=16, offset=-8) == -24


def test_learn_offset_explains_a_clipped_landing():
    # Planned -40 (two rows up) but landed one row up: the menu was shifted 20 px.
    assert hp.learn_offset(-40, 5, 4, 20) == 20
    assert hp.learn_offset(-40, 5, 3, 20) == 0


def test_leg_verdicts():
    assert hp.leg_verdict("ffffcccc6666", "000000000000", "ffffcccc6666")[0] == "PERSISTED"
    assert hp.leg_verdict("ffffcccc6666", "000000000000", "000000000000")[0] == "REVERTED"
    assert hp.leg_verdict("ffffcccc6666", "000000000000", None)[0] == "UNMEASURED"
    # Black chosen on a guest that already starts black: persistence is indistinguishable.
    assert hp.leg_verdict("000000000000", "000000000000", "000000000000")[0] == "UNMEASURED"


def _result(restart="PERSISTED", relaunch="PERSISTED", converged=True, dserr="0000"):
    return {"colors": [{"name": "Gold", "converged": converged, "hiliteRGB": "ffffcccc6666"},
                       {"name": "Graphite", "converged": True, "hiliteRGB": "cccccccccccc"}],
            "readings": [{"step": "initial", "dserr": dserr}],
            "restart": {"verdict": restart, "reason": "r"},
            "relaunch": {"verdict": relaunch, "reason": "r"}, "harness_errors": []}


def test_judge_positive_and_negative_control():
    assert hp.judge(_result()) == ("PASS", [])
    assert hp.judge(_result(restart="REVERTED"))[0] == "FAIL"
    assert hp.judge(_result(relaunch="UNMEASURED"))[0] == "UNMEASURED"
    assert hp.judge(_result(converged=False))[0] == "FAIL"
    assert hp.judge(_result(dserr="000b"))[0] == "FAIL"
    control = _result(restart="REVERTED", relaunch="REVERTED")
    assert hp.judge(control, negative_control=True) == ("PASS", [])
    assert hp.judge(_result(), negative_control=True)[0] == "FAIL"


def test_judge_rejects_two_names_with_one_rgb():
    result = _result()
    result["colors"][1]["hiliteRGB"] = "ffffcccc6666"
    assert hp.judge(result)[0] == "FAIL"


def test_judge_harness_error_is_unmeasured_not_pass():
    result = _result()
    result["harness_errors"] = ["HarnessRefusal: only 3.1 GiB free"]
    assert hp.judge(result)[0] == "UNMEASURED"


# ------------------------------------------------------------------- launch inputs

def test_launch_command_owns_home_and_forwards_emulator_args(monkeypatch):
    monkeypatch.setattr(hp.itc, "SHEEP", Path("/x/sheep"))
    cmd = hp.launch_command(Path("/d/t.dsk"), "newworld-native-product-v0228", "lbl", 360,
                            Path("/a/ui"), Path("/d/home"), ["NS_NVRAM_NATIVE_WIRE=1"],
                            ["--nvram-id", "ab"])
    assert cmd[:3] == ["/x/sheep", "boot", "--system"]
    assert "--relaunch-on-restart" not in cmd
    assert cmd[cmd.index("HOME=/d/home") - 1] == "--env"
    assert "NS_NVRAM_NATIVE_WIRE=1" in cmd and "NS_UI_DUMP_DIR=/a/ui" in cmd
    assert not any(token.startswith("NS_NEWWORLD_RESTART=") for token in cmd)
    assert cmd[-4:] == ["--", "--", "--nvram-id", "ab"]

    assert "--" not in hp.launch_command(Path("/d/t.dsk"), "p", "l", 1, Path("/u"),
                                         Path("/h"), [], [])


def test_parse_env_refuses_home_and_duplicates():
    assert hp.parse_env(["A=1", "B=2"]) == ["A=1", "B=2"]
    for bad in (["HOME=/x"], ["A=1", "A=2"], ["noequals"]):
        with pytest.raises(argparse.ArgumentTypeError):
            hp.parse_env(bad)


def test_nvram_pass_fds_only_from_explicit_option():
    assert hp.nvram_pass_fds([]) == ()
    assert hp.nvram_pass_fds(["--nvram-transition-fd", "70"]) == (70,)
    with pytest.raises(argparse.ArgumentTypeError):
        hp.nvram_pass_fds(["--nvram-transition-fd"])


def test_main_refuses_existing_keep_dir_before_booting(tmp_path, monkeypatch):
    disk = tmp_path / "d.dsk"
    disk.write_bytes(b"\0" * 512)
    keep = tmp_path / "keep"
    keep.mkdir()
    monkeypatch.setattr(hp, "drive", lambda run: pytest.fail("must not boot"))
    with pytest.raises(SystemExit) as exc:
        hp.main(["--system", str(disk), "--keep-work", str(keep)])
    assert exc.value.code == 2


# ------------------------------------------------------------------- converging selection

class FakeGuest:
    """A popup that obeys drags with a configurable clip shift and dropped gestures."""

    def __init__(self, selected=5, shift_px=0, drop_first=0, rgb_lag=0, rgb=None):
        self.selected = selected
        self.shift_px = shift_px
        self.drop = drop_first
        self.rgb_lag = rgb_lag
        self.table = dict(rgb or RGB)
        self.drags = []
        self.frames = []
        self.pending = 0
        self.current_rgb = self.table[selected]

    def held_menu_review_select(self, x, y, path, review, settle=1.5):
        self.frames.append(path)
        left, top, right, bottom = review(path)
        dy = (top + bottom) // 2 - y
        self.drags.append(dy)
        if self.drop:
            self.drop -= 1
            return
        rows = round((dy + self.shift_px) / 16)
        self.selected = max(1, min(10, self.selected + rows))
        self.pending = self.rgb_lag

    def snapshot(self):
        if self.pending:
            self.pending -= 1
        else:
            self.current_rgb = self.table[self.selected]
        return snap(selected=self.selected, rgb=self.current_rgb)


def _run(guest, monkeypatch, tmp_path):
    clock = [0.0]

    def sleep(seconds):
        clock[0] += seconds

    def monotonic():
        clock[0] += 0.01   # every poll costs a little time, so bounded loops end
        return clock[0]
    monkeypatch.setattr(hp, "time", SimpleNamespace(sleep=sleep, monotonic=monotonic,
                                                    time=lambda: 0.0))
    run = hp.Run.__new__(hp.Run)
    run.vnc = guest
    run.artifacts = tmp_path
    run.ui = tmp_path / "ui"
    run.result = {"readings": [], "colors": []}
    run.args = SimpleNamespace(row_height=16.0)
    run.screen_height = 480
    run.snapshot = lambda timeout=5.0: guest.snapshot()
    run.capture = lambda tag, s=None: None
    run.log = lambda *a, **k: None
    run.alive = lambda: True
    return run


def test_select_color_converges_on_selection_and_rgb(monkeypatch, tmp_path):
    guest = FakeGuest(selected=5)
    entry = _run(guest, monkeypatch, tmp_path).select_color("Green")
    assert entry["converged"] and entry["hiliteRGB"] == RGB[3] and entry["index"] == 3
    assert entry["name"] == "Green" and entry["source"] == "geometry"
    assert guest.drags == [-32] and guest.frames[0].endswith("popup-open-3-0.png")


def test_select_color_replans_after_a_clipped_landing(monkeypatch, tmp_path):
    guest = FakeGuest(selected=5, shift_px=16)   # every drag lands one row lower
    entry = _run(guest, monkeypatch, tmp_path).select_color("1")
    assert entry["converged"] and guest.selected == 1
    # -64 lands on 2 (one row short): the learned 16 px shift makes the second drag -32.
    assert guest.drags == [-64, -32]


def test_select_color_clamps_an_offscreen_release_and_replans(monkeypatch, tmp_path):
    # From Other… (10) at y=170, Azul is 144 px up: on a short screen the release is clamped
    # to the first row below the menu bar, lands short, and the next drag finishes the job.
    guest = FakeGuest(selected=10)
    run = _run(guest, monkeypatch, tmp_path)
    run.screen_height = 480
    guest_y = 170
    entry = run.select_color("Azul")
    assert entry["converged"] and guest.selected == 1
    assert guest_y + guest.drags[0] >= hp.MENU_TOP_Y


def test_select_color_retries_a_dropped_gesture(monkeypatch, tmp_path):
    guest = FakeGuest(selected=5, drop_first=1)
    entry = _run(guest, monkeypatch, tmp_path).select_color("4")
    assert entry["converged"] and guest.drags == [-16, -16]


def test_select_color_waits_for_the_panel_to_apply_rgb(monkeypatch, tmp_path):
    guest = FakeGuest(selected=5, rgb_lag=3)
    entry = _run(guest, monkeypatch, tmp_path).select_color("3")
    assert entry["converged"] and entry["hiliteRGB"] == RGB[3]


def test_select_color_without_rgb_change_does_not_converge(monkeypatch, tmp_path):
    table = dict(RGB)
    table[3] = table[5]                 # the selection moves, the colour never does
    guest = FakeGuest(selected=5, rgb=table)
    entry = _run(guest, monkeypatch, tmp_path).select_color("3")
    assert not entry["converged"] and "rgb=" in entry["reason"]


def test_show_highlight_popup_clicks_the_measured_tab_until_visible(monkeypatch, tmp_path):
    guest = FakeGuest(selected=5)
    shown = {"visible": False}
    clicks = []
    guest.snapshot = lambda: snap(visible=shown["visible"])
    guest.held_click = lambda x, y, **k: (clicks.append((x, y)), shown.update(visible=True))
    run = _run(guest, monkeypatch, tmp_path)
    _, popup = run.show_highlight_popup()
    assert popup.visible and clicks == [(92 + 121, 101 - 15)]


def test_select_color_cancels_an_accidental_color_picker(monkeypatch, tmp_path):
    guest = FakeGuest(selected=10)
    picker = {"open": False, "first": True}
    real_drag = guest.held_menu_review_select

    def drag(*a, **k):
        if picker["first"]:            # the first release lands on Other… and opens the picker
            picker.update(first=False, open=True)
            guest.drags.append(None)
            return
        real_drag(*a, **k)
    keys = []
    guest.held_menu_review_select = drag
    guest.key = lambda name: (keys.append(name), picker.update(open=False))
    base = guest.snapshot
    guest.snapshot = lambda: snap(title="Color Picker") if picker["open"] else base()
    entry = _run(guest, monkeypatch, tmp_path).select_color("Green")
    assert keys == ["esc"] and entry["converged"] and guest.selected == 3


def _finder(front_title, role=None):
    return uidump.Snapshot({"sysVersion": "9.2.2", "frontWindowIndex": 0, "windows": [
        {"index": 0, "title": front_title, "visible": True, "active": True, "role": role,
         "contentBounds": _rect(0, 0, 10, 10), "structBounds": _rect(0, 0, 10, 10)}],
        "menuBar": {"menus": [{"title": "Special", "items": []}]}})


def test_open_step_accepts_a_late_open_instead_of_demanding_the_parent(monkeypatch, tmp_path):
    # validate3: the open landed after the helper gave up; the target being front is success.
    frames = iter([_finder("Desktop", role="desktop"), _finder("Vol")])
    opens = []
    run = _run(FakeGuest(), monkeypatch, tmp_path)
    run.snapshot = lambda timeout=5.0: next(frames)

    def late_open(*a, **k):
        opens.append(a[2])
        raise TimeoutError("not yet")
    monkeypatch.setattr(hp.uidump, "finder_open_and_wait", late_open)
    run.open_step("Vol", "Desktop")
    assert opens == ["Vol"]


def test_open_step_never_types_into_a_non_parent_window(monkeypatch, tmp_path):
    run = _run(FakeGuest(), monkeypatch, tmp_path)
    run.snapshot = lambda timeout=5.0: _finder("Some Other Window")
    monkeypatch.setattr(hp.uidump, "finder_open_and_wait",
                        lambda *a, **k: pytest.fail("typed into the wrong window"))
    with pytest.raises(hp.GuestFailure):
        run.open_step("Vol", "Desktop", timeout=5.0)


def test_restart_proof_needs_guest_reset_and_the_same_rundirs_exit_75():
    old = Path("/tmp/ss-slots/slot1/runs/r1")
    launcher = (f"SLOT=1 RUNDIR={old} EXIT=75 TIMED_OUT=0 LOG={old}/boot.log\n"
                "ss-slot-boot: launching ...\n")
    reset = hp.RESET_ACK + "; exiting for relaunch (#460)\n"
    proof = hp.restart_proof(reset, launcher, old)
    assert proof == {"guest_reset": True, "slot_exit_75": True, "sheep_note": False}
    assert not hp.restart_proof("", launcher, old)["guest_reset"]
    other = launcher.replace(str(old), "/tmp/ss-slots/slot0/runs/r9")
    assert not hp.restart_proof(reset, other, old)["slot_exit_75"]          # someone else's
    assert not hp.restart_proof(reset, launcher.replace("EXIT=75", "EXIT=0"), old)["slot_exit_75"]


def _special(items):
    return uidump.Snapshot({"windows": [], "frontWindowIndex": -1, "menuBar": {"menus": [
        {"title": "Special", "items": [{"index": i, "text": t} for i, t in items]}]}})


def test_special_item_y_keys_rows_by_label_not_record_index():
    # validate4: record [7 Sleep, 8 Restart, 9 Shut Down], but Sleep is not drawn and a drag
    # to y=140 (the "index 8" row) shut the guest down. Restart targets the lower half
    # (y=124 in 113..128) matching Shut Down = 140 / ROW_HEIGHT = 16.0.
    with_sleep = _special([(1, "Empty Trash…"), (7, "Sleep"), (8, "Restart"), (9, "Shut Down ")])
    assert hp.special_item_y(with_sleep, ("Restart",)) == 124
    assert hp.special_item_y(with_sleep, ("Shut Down", "Shut Down ")) == 140
    assert hp.special_item_y(_special([(7, "Restart"), (8, "Shut Down")]), ("Restart",)) == 124
    for unmeasured in ([(10, "Restart")], [(7, "Restart"), (8, "Sleep"), (9, "Shut Down")]):
        with pytest.raises(hp.GuestFailure):
            hp.special_item_y(_special(unmeasured), ("Restart",))


def test_special_y_waits_out_an_empty_post_relaunch_menu(monkeypatch, tmp_path):
    # validate6: the first post-relaunch snapshot had no Special items.
    full = _special([(7, "Sleep"), (8, "Restart"), (9, "Shut Down ")])
    full.raw.update(sysVersion="9.2.2", frontWindowIndex=0, windows=[
        {"index": 0, "title": "Desktop", "role": "desktop", "visible": True, "active": True,
         "contentBounds": _rect(0, 0, 9, 9), "structBounds": _rect(0, 0, 9, 9)}])
    full = uidump.Snapshot(full.raw)
    frames = iter([_special([]), full])
    run = _run(FakeGuest(), monkeypatch, tmp_path)
    run.snapshot = lambda timeout=5.0: next(frames)
    assert run.special_y(("Shut Down", "Shut Down ")) == 140


def test_stop_own_launch_signals_only_the_lease_matched_slot_wrapper(monkeypatch, tmp_path):
    rundir = tmp_path / "slot1" / "runs" / "r1"
    rundir.mkdir(parents=True)
    (rundir / "boot.log").write_text("")
    killed = []
    monkeypatch.setattr(hp.os, "kill", lambda pid, sig: killed.append((pid, sig)))

    class Proc:
        def terminate(self):
            killed.append(("child", "TERM"))

        def wait(self, timeout=None):
            return 0
    run = hp.Run.__new__(hp.Run)
    run.boot_log, run.proc, run.log = rundir / "boot.log", Proc(), lambda *a, **k: None
    lease = tmp_path / "slot1" / "lease"
    lease.write_text(f"rundir={rundir}\nwrapper_pid=4242\n")
    run.stop_own_launch()
    assert killed == [(4242, hp.signal.SIGTERM), ("child", "TERM")]
    killed.clear()
    lease.write_text("rundir=/tmp/someone-else\nwrapper_pid=4242\n")   # not ours: child only
    run.stop_own_launch()
    assert killed == [("child", "TERM")]


# ------------------------------------------------------------------- intentional black (#2681)

def _item(index, kind, text, rect, **extra):
    return {"index": index, "type": kind, "text": text, "rect": rect, **extra}


def picker_snap(pane="HSV", rgb="9999ccccffff", value_text=None):
    """A Color Picker snapshot shaped like dumps/hilite-black-20261031 disc1/disc2 (9.2.2).
    `value_text` is the focused third field's live TERecord text (None: not focused)."""
    items = [_item(1, "button", "OK", _rect(488, 322, 562, 342), actionable=True),
             _item(2, "button", "Cancel", _rect(400, 322, 474, 342), actionable=True),
             _item(3, "userItem", "", _rect(77, 71, 170, 309)),
             _item(4, "editText", "jkc", _rect(16461, 315, 16493, 331), hidden=True),
             _item(6, "userItem", "", _rect(493, 80, 549, 112)),
             _item(7, "userItem", "", _rect(493, 118, 549, 150)),
             _item(13, "staticText", "Original:", _rect(432, 88, 488, 104)),
             _item(14, "staticText", "New:", _rect(432, 126, 488, 142))]
    third = {"HSV": "Value:", "HLS": "Lightness:"}.get(pane)
    if third is not None:
        items += [_item(8, "editText", "", _rect(496, 211, 524, 227)),
                  _item(9, "editText", "", _rect(496, 245, 524, 261)),
                  _item(10, "editText", value_text or "", _rect(496, 279, 524, 295),
                        **({"liveState": "live", "live": {"source": "TERecord",
                                                          "text": value_text, "focused": True}}
                           if value_text is not None else {})),
                  _item(15, "staticText", "Hue Angle:", _rect(411, 211, 485, 227)),
                  _item(16, "staticText", "Saturation:", _rect(411, 245, 485, 261)),
                  _item(17, "staticText", third, _rect(411, 279, 485, 295))]
    elif pane == "RGB":   # labels 250 px left of their fields, past a slider: never typed into
        items += [_item(8, "editText", "", _rect(496, 168, 524, 184)),
                  _item(14, "staticText", "Red:", _rect(192, 168, 237, 184))]
    data = {"frontWindowIndex": 0, "screen": {"width": 640, "height": 480},
            "windows": [{"index": 0, "title": "Color Picker", "isDialog": True, "visible": True,
                         "active": True, "contentBounds": _rect(70, 64, 570, 351),
                         "structBounds": _rect(69, 63, 571, 352), "items": items}]}
    if rgb is not None:
        data["hiliteRGB"] = {"status": "readable", "valueHex": rgb}
    return uidump.Snapshot(data)


def test_is_black_spec_any_case():
    assert hp.is_black_spec("Black") and hp.is_black_spec(" black ") and hp.is_black_spec("BLACK")
    assert not hp.is_black_spec("Blue") and not hp.is_black_spec("10")


def test_picker_pane_names_the_black_field_by_its_label():
    name, fields = hp.picker_pane(picker_snap("HSV").front_window())
    assert name == "HSV" and [f.index for f in fields] == [10]
    name, fields = hp.picker_pane(picker_snap("HLS").front_window())
    assert name == "HLS" and [f.index for f in fields] == [10]
    # Crayon (no fields) and RGB (labels far from fields) are not typed into; the hidden
    # off-screen editText (left 16461) is never a candidate.
    assert hp.picker_pane(picker_snap("Crayon").front_window()) is None
    assert hp.picker_pane(picker_snap("RGB").front_window()) is None


def test_picker_list_rows_and_new_swatch_come_from_live_rects():
    win = picker_snap().front_window()
    assert hp.picker_list_rows(win) == [(115, 98), (115, 157), (115, 216), (115, 275)]
    assert hp.picker_new_swatch(win) == uidump.Rect(493, 118, 549, 150)


def test_swatch_is_black():
    assert hp.swatch_is_black([(0, 0, 0), (8, 8, 8, 255)])
    assert not hp.swatch_is_black([(0, 0, 0), (153, 204, 255)])
    assert not hp.swatch_is_black([])   # nothing sampled is not black


def test_black_leg_needs_a_store_witness_because_null_nvram_reads_black():
    lavender, black = hp.FACTORY_LAVENDER, hp.BLACK_RGB
    # Lavender start, black chosen, black read back: persistence OR a lost store.
    assert hp.leg_verdict(black, lavender, black)[0] == "UNMEASURED"
    verdict, why = hp.leg_verdict(black, lavender, black, store_witness=False)
    assert verdict == "UNMEASURED" and "absent" in why
    assert hp.leg_verdict(black, lavender, black, store_witness=True)[0] == "PERSISTED"
    # Reading back the starting lavender is a clean revert, witness or not.
    assert hp.leg_verdict(black, lavender, lavender)[0] == "REVERTED"
    # Black chosen on a guest that started black stays unmeasured even with a witness.
    assert hp.leg_verdict(black, black, black, store_witness=True)[0] == "UNMEASURED"
    # Non-black colours do not need the witness.
    assert hp.leg_verdict("ccccffff6666", black, "ccccffff6666")[0] == "PERSISTED"


def test_judge_black_without_witness_is_unmeasured_not_pass():
    result = _result()
    for leg in ("restart", "relaunch"):
        result[leg] = dict(zip(("verdict", "reason"),
                               hp.leg_verdict(hp.BLACK_RGB, hp.FACTORY_LAVENDER, hp.BLACK_RGB)))
    assert hp.judge(result)[0] == "UNMEASURED"


class FakePickerGuest(FakeGuest):
    """FakeGuest plus Other… -> Color Picker: a drag landing on 10 opens the picker. The
    Value field behaves as disc5 measured it: Cmd-A does nothing, Delete removes the last
    character, typing appends. OK with Value "0" applies `ok_sets`; Escape cancels."""

    VALUE_EDGE = (521, 287)   # right edge of the Value field (496..524 x 279..295)

    def __init__(self, selected=1, pane="HSV", ok_sets=None, drop_keys=0, value="100", **kw):
        super().__init__(selected=selected, **kw)
        self.table[10] = "0003" * 3   # whatever custom colour Other… held before
        self.picker = False
        self.pane = pane
        self.value = value
        self.focus = None
        self.drop_keys = drop_keys    # keystrokes lost before the click's focus landed
        self.ok_sets = ok_sets or hp.BLACK_RGB
        self.clicks = []
        self.keys = []

    @property
    def typed(self):
        return [self.value] if self.value == "0" else []

    def held_menu_review_select(self, x, y, path, review, settle=1.5):
        super().held_menu_review_select(x, y, path, review, settle)
        if self.selected == 10:
            self.picker = True

    def held_click(self, x, y, **_):
        self.clicks.append((x, y))
        if not self.picker:
            return
        if (x, y) == (115, 275):
            self.pane = "HSV"
        elif (x, y) == self.VALUE_EDGE:
            self.focus = "value"
        elif (x, y) == (525, 332):     # OK
            self.picker = False
            if self.value == "0":
                self.table[10] = self.ok_sets

    def key(self, name):
        self.keys.append(name)
        if name == "esc":
            self.picker = False
        elif name == "bsp" and self.focus == "value" and not self.drop_keys:
            self.value = self.value[:-1]

    def type_text(self, text, delay=0.0):
        if self.drop_keys:
            self.drop_keys -= 1
            return
        if self.focus == "value":
            self.value += text

    def snapshot(self):
        if self.picker:
            return picker_snap(self.pane, rgb=self.current_rgb,
                               value_text=self.value if self.focus == "value" else None)
        return super().snapshot()


def _black_run(guest, monkeypatch, tmp_path):
    run = _run(guest, monkeypatch, tmp_path)
    run.swatch_black = lambda snap, tag: guest.typed == ["0"]
    return run


def test_picker_ok_does_not_accept_a_different_front_window_while_picker_exists(monkeypatch, tmp_path):
    guest = FakePickerGuest(selected=1)
    run = _black_run(guest, monkeypatch, tmp_path)
    data = snap(selected=1).raw
    background = dict(picker_snap().raw["windows"][0], index=1)
    data["windows"].append(background)
    # Shape from the retained failure: the picker remains in the complete
    # window list. Deliberately vary the front owner, which was the old bug.
    run.snapshot = lambda: uidump.Snapshot(data)
    record = {}
    assert run.picker_ok("HSV", record) is False
    assert "ok" not in record and not guest.clicks


def test_picker_ok_requires_two_consecutive_positive_absence_samples(monkeypatch, tmp_path):
    guest = FakePickerGuest(selected=1)
    guest.picker = True
    run = _black_run(guest, monkeypatch, tmp_path)
    absent = snap(selected=10, rgb=hp.BLACK_RGB)
    empty = uidump.Snapshot({"windows": [], "frontWindowIndex": -1})
    samples = [empty, picker_snap(), absent, picker_snap(), absent, absent]
    consumed = []
    def snapshot():
        current = samples.pop(0) if samples else absent
        consumed.append(current)
        return current
    run.snapshot = snapshot
    record = {}
    assert run.picker_ok("HSV", record) is True
    assert len(consumed) == 6 and record["ok_absence_samples"] == 2
    assert record["ok_clicks"] == [0]


def test_select_black_from_a_named_colour_converges_through_the_picker(monkeypatch, tmp_path):
    guest = FakePickerGuest(selected=1)              # Azul
    entry = _black_run(guest, monkeypatch, tmp_path).select_color("Black")
    assert entry["converged"] and entry["hiliteRGB"] == hp.BLACK_RGB and entry["changed"]
    assert entry["index"] == 10 and guest.selected == 10 and not guest.picker
    assert guest.drags == [144] and guest.typed == ["0"] and guest.keys[-1] == "tab"
    assert entry["attempts"][0]["pane"] == "HSV"


def test_select_black_reaches_a_known_pane_from_another_picker(monkeypatch, tmp_path):
    guest = FakePickerGuest(selected=1, pane="Crayon")   # the panel remembered Crayon
    entry = _black_run(guest, monkeypatch, tmp_path).select_color("black")
    assert entry["converged"] and entry["attempts"][0]["list_clicks"] == [(115, 275)]


def test_select_black_clears_the_field_with_delete_not_select_all(monkeypatch, tmp_path):
    # disc5: Cmd-A is a no-op in the picker's fields, so "100" + "0" would read "1000".
    guest = FakePickerGuest(selected=1, value="100")
    entry = _black_run(guest, monkeypatch, tmp_path).select_color("Black")
    assert entry["converged"] and guest.value == "0"
    assert "super-a" not in guest.keys and guest.keys.count("bsp") == 4   # len("100") + 1


def test_select_black_retypes_until_the_field_reads_zero(monkeypatch, tmp_path):
    # Lost keystrokes: the field's live TERecord text is re-read and the clear+0 repeated
    # before Tab commits it.
    guest = FakePickerGuest(selected=1, drop_keys=2)
    entry = _black_run(guest, monkeypatch, tmp_path).select_color("Black")
    assert entry["converged"] and entry["attempts"][0]["typed"] == [True]
    assert guest.clicks.count(FakePickerGuest.VALUE_EDGE) == 3


def test_type_zero_reports_an_unconfirmed_field(monkeypatch, tmp_path):
    guest = FakePickerGuest(selected=1, drop_keys=99)
    guest.picker = True
    run = _black_run(guest, monkeypatch, tmp_path)
    field = hp.picker_pane(picker_snap().front_window())[1][0]
    assert run.type_zero(field) is False and guest.keys.count("tab") == 1


def test_select_black_replans_a_short_landing_before_the_picker_opens(monkeypatch, tmp_path):
    guest = FakePickerGuest(selected=1, shift_px=-16)   # every drag lands one row short
    entry = _black_run(guest, monkeypatch, tmp_path).select_color("Black")
    assert entry["converged"] and guest.drags == [144, 32]


def test_select_black_cancels_an_unknown_pane_and_does_not_converge(monkeypatch, tmp_path):
    guest = FakePickerGuest(selected=1, pane="RGB")
    guest.held_click = lambda x, y, **_: guest.clicks.append((x, y))   # list clicks do nothing
    entry = _black_run(guest, monkeypatch, tmp_path).select_color("Black")
    assert not entry["converged"] and "esc" in guest.keys
    assert all(a["outcome"] == "no-known-pane" for a in entry["attempts"])
    assert guest.table[10] != hp.BLACK_RGB      # nothing was OK'd


def test_select_black_does_not_converge_when_ok_leaves_a_non_black_colour(monkeypatch, tmp_path):
    guest = FakePickerGuest(selected=1, ok_sets="0001" * 3)
    entry = _black_run(guest, monkeypatch, tmp_path).select_color("Black")
    assert not entry["converged"] and "rgb=" in entry["reason"]


def test_store_witness_reads_only_the_current_legs_boot_log(tmp_path):
    run = hp.Run.__new__(hp.Run)
    run.result = {}
    run.args = SimpleNamespace(store_witness=None)
    run.boot_log = tmp_path / "boot.log"
    run.boot_log.write_text("[NVRAM-NATIVE-WIRE] OWNER admitted generation=2\n")
    assert run.store_witness("restart") is None
    run.args.store_witness = "OWNER admitted"
    assert run.store_witness("restart") is True
    run.boot_log = tmp_path / "boot2.log"
    run.boot_log.write_text("no token here\n")
    assert run.store_witness("relaunch") is False
    assert run.result["store_witness"]["relaunch"]["present"] is False


def test_run_restart_same_pid_lifecycle_and_witness(tmp_path, monkeypatch):
    log_path = tmp_path / "boot.log"
    gen0_text = (
        "[NVRAM-NATIVE-WIRE] OWNER admitted generation=1\n"
        "[READY] desktop settled\n"
        "[SYSV] osVersion=0x0922\n"
    )
    unwind_text = (
        "[CUDA] authentic guest RESET acknowledged\n"
        "[CUDA] authentic guest RESET acknowledged; unwinding CPU\n"
    )
    gen1_text = (
        "[NVRAM-NATIVE-WIRE] RESTART reset to firmware phase; owner lock retained\n"
        "[READY] desktop settled\n"
        "[SYSV] osVersion=0x0922\n"
    )
    full_log = gen0_text + unwind_text + gen1_text
    log_path.write_text(full_log)

    run = hp.Run.__new__(hp.Run)
    run.args = SimpleNamespace(
        restart_mode="same-pid",
        store_witness="[NVRAM-NATIVE-WIRE] OWNER admitted",
        launch_timeout=30.0,
        ready_timeout=10.0,
        settle=0.0,
    )
    run.boot_log = log_path
    run.guard = None
    run.proc = SimpleNamespace(poll=lambda: None)
    run.vnc = SimpleNamespace(close=lambda **_: None)
    run.steps = open(os.devnull, "w")
    run.result = {"launches": [{"ordinal": "boot", "boot_logs": [str(log_path)]}]}
    run._gen_offset = 0

    monkeypatch.setattr(hp.vmr, "_finder_shutdown_select", lambda *a, **kw: None)
    monkeypatch.setattr(run, "special_y", lambda *a: 100)

    run.restart()

    assert run.result["restart_proof"]["guest_reset"] is True
    assert run.result["restart_proof"]["in_process_unwind"] is True
    assert run.result["restart_proof"]["same_boot_log"] is True
    assert run.result["restart_proof"]["same_pid_live"] is True
    assert run.result["restart_proof"]["post_reset_ready"] is True
    assert run._gen_offset == len(gen0_text + unwind_text)
    assert run.finish_text() == gen1_text
    assert run.store_witness("restart") is True


def test_run_restart_same_pid_negative_missing_unwind(tmp_path, monkeypatch, virtual_time):
    clock = virtual_time(hilite)
    log_path = tmp_path / "boot.log"
    log_path.write_text(
        "[READY] desktop settled\n"
        "[SYSV] osVersion=0x0922\n"
        "[CUDA] authentic guest RESET acknowledged\n"
    )
    run = hp.Run.__new__(hp.Run)
    run.args = SimpleNamespace(
        restart_mode="same-pid",
        store_witness=None,
        launch_timeout=5.0,
        ready_timeout=5.0,
        settle=0.0,
    )
    run.boot_log = log_path
    run.guard = None
    run.proc = SimpleNamespace(poll=lambda: None)
    run.vnc = SimpleNamespace(close=lambda **_: None)
    run.steps = open(os.devnull, "w")
    run.result = {"launches": [{"ordinal": "boot"}]}
    run._gen_offset = 0

    monkeypatch.setattr(hp.vmr, "_finder_shutdown_select", lambda *a, **kw: None)
    monkeypatch.setattr(run, "special_y", lambda *a: 100)

    with pytest.raises(hp.GuestFailure, match="did not observe"):
        run.restart()
    assert 30 <= clock.now < 30.2


def test_run_restart_same_pid_negative_missing_retained_token(tmp_path, monkeypatch):
    log_path = tmp_path / "boot.log"
    gen0_text = (
        "[NVRAM-NATIVE-WIRE] OWNER admitted generation=1\n"
        "[READY] desktop settled\n"
        "[SYSV] osVersion=0x0922\n"
    )
    unwind_text = (
        "[CUDA] authentic guest RESET acknowledged\n"
        "[CUDA] authentic guest RESET acknowledged; unwinding CPU\n"
    )
    gen1_text = (
        "[READY] desktop settled\n"
        "[SYSV] osVersion=0x0922\n"
    )
    log_path.write_text(gen0_text + unwind_text + gen1_text)

    run = hp.Run.__new__(hp.Run)
    run.args = SimpleNamespace(
        restart_mode="same-pid",
        store_witness="[NVRAM-NATIVE-WIRE] OWNER admitted",
        launch_timeout=10.0,
        ready_timeout=5.0,
        settle=0.0,
    )
    run.boot_log = log_path
    run.guard = None
    run.proc = SimpleNamespace(poll=lambda: None)
    run.vnc = SimpleNamespace(close=lambda **_: None)
    run.steps = open(os.devnull, "w")
    run.result = {"launches": [{"ordinal": "boot", "boot_logs": [str(log_path)]}]}
    run._gen_offset = 0

    monkeypatch.setattr(hp.vmr, "_finder_shutdown_select", lambda *a, **kw: None)
    monkeypatch.setattr(run, "special_y", lambda *a: 100)

    run.restart()
    # Gen 1 lacks RESTART reset to firmware phase, so store_witness should return False
    assert run.store_witness("restart") is False


def test_run_restart_same_pid_negative_stale_ready(tmp_path):
    log_path = tmp_path / "boot.log"
    # Gen 0 has ready, but Gen 1 has no new READY after _gen_offset
    log_path.write_text(
        "[READY] desktop settled\n"
        "[SYSV] osVersion=0x0922\n"
        "[CUDA] authentic guest RESET acknowledged\n"
        "[CUDA] authentic guest RESET acknowledged; unwinding CPU\n"
        "guest rebooting into firmware...\n"
    )
    run = hp.Run.__new__(hp.Run)
    run.args = SimpleNamespace(
        restart_mode="same-pid",
        launch_timeout=5.0,
        ready_timeout=0.1,
        settle=0.0,
    )
    run.boot_log = log_path
    run.guard = None
    run.proc = SimpleNamespace(poll=lambda: None)
    run.vnc = None
    run.steps = open(os.devnull, "w")
    run.result = {"launches": [{"ordinal": "boot", "boot_logs": [str(log_path)]}]}
    # Offset is set past the unwind line
    run._gen_offset = log_path.read_text().index("guest rebooting")

    with pytest.raises(hp.GuestFailure, match="no \\[READY\\] desktop settled with \\[SYSV\\] osVersion=0x0922"):
        run.await_ready("restart", launch_timeout=5.0)


# ------------------------------------------------------------------- native NVRAM wiring (#3678)

DEVICE = "0123456789abcdef0123456789abcdef"
GREEN_RGB = "ccccffff6666"


def test_leg_verdict_enforces_absent_store_witness_for_any_color():
    lavender = hp.FACTORY_LAVENDER
    # Non-black colour with explicit store_witness=False must be UNMEASURED, never PASS or FAIL.
    assert hp.leg_verdict(GREEN_RGB, lavender, GREEN_RGB, store_witness=False)[0] == "UNMEASURED"
    assert hp.leg_verdict(GREEN_RGB, lavender, lavender, store_witness=False)[0] == "UNMEASURED"
    assert hp.leg_verdict(GREEN_RGB, lavender, GREEN_RGB, store_witness=True)[0] == "PERSISTED"
    assert hp.leg_verdict(GREEN_RGB, lavender, lavender, store_witness=True)[0] == "REVERTED"


def _stub_hilite_main(monkeypatch, tmp_path: Path, *, boot_log_text: str, relaunch_log_text: str,
                      restart_rgb: str, relaunch_rgb: str, initial_rgb: str = hp.FACTORY_LAVENDER):
    """Stub disk cloning, profile discovery, and Run launch/UI for offline main() tests."""
    tmp_path.mkdir(parents=True, exist_ok=True)
    disk = tmp_path / "source.dsk"
    disk.write_bytes(b"disk")
    launched: list[dict] = []

    class FakeRun(hilite.Run):
        def launch(self, ordinal: str) -> None:
            command = hp.launch_command(
                self.clone, self.profile, f"fake-{ordinal}", self.args.boot_timeout,
                self.ui, self.home, self.args.env, self.args.emulator_args,
            )
            pass_fds = hp.nvram_pass_fds(self.args.emulator_args)
            launched.append({
                "ordinal": ordinal,
                "command": command,
                "pass_fds": pass_fds,
                "env": list(self.args.env),
                "emulator_args": list(self.args.emulator_args),
                "store_witness": self.args.store_witness,
            })
            log_path = self.artifacts / f"sim-{ordinal}.log"
            log_path.write_text(boot_log_text if ordinal == "boot" else relaunch_log_text)
            self.boot_log = log_path
            self.proc = None
            self.reader = None
            self.result["launches"].append({
                "ordinal": ordinal,
                "command": command,
                "boot_logs": [str(log_path)],
            })
            self._gen_offset = (
                boot_log_text.index(hilite.CUDA_UNWIND) + len(hilite.CUDA_UNWIND) + 1
                if ordinal == "boot" and hilite.CUDA_UNWIND in boot_log_text
                else 0
            )

        def read(self, step: str, **extra) -> dict:
            rgb = {
                "initial": initial_rgb,
                "before-restart": GREEN_RGB,
                "after-restart": restart_rgb,
                "after-relaunch": relaunch_rgb,
            }[step]
            record = {"step": step, "hiliteRGB": rgb, "dserr": "0000", "front": "Desktop", **extra}
            self.result["readings"].append(record)
            return record

        def open_appearance(self):
            return None, None

        def select_color(self, spec: str, attempts: int = 6) -> dict:
            rgb = {"Azul": "33339999ffff", "Purple": "99996666ffff", "Green": GREEN_RGB}.get(spec, GREEN_RGB)
            entry = {"spec": spec, "name": spec, "index": 1, "converged": True, "hiliteRGB": rgb}
            self.result["colors"].append(entry)
            return entry

        def close_appearance(self, attempts: int = 3) -> None:
            pass

        def restart(self) -> None:
            pass

        def shutdown(self, ordinal: str) -> None:
            pass

    monkeypatch.setitem(hilite._HOOKS, "clone_disk", lambda src, dst: dst.write_bytes(src.read_bytes()))
    monkeypatch.setitem(hilite._HOOKS, "selected_profile", lambda _d: "newworld-native-product-v0228")
    monkeypatch.setitem(hilite._HOOKS, "fast_path_receipts", lambda text, **_kw: {"jitFastPathState": "LIVE"})
    monkeypatch.setattr(hilite, "Run", FakeRun)
    monkeypatch.setattr(hilite.vnc_driver, "shutdown", lambda: None)
    monkeypatch.setattr(hilite, "free_gib", lambda _p: 100.0)
    orig_mkdtemp = hilite.tempfile.mkdtemp
    monkeypatch.setattr(hilite.tempfile, "mkdtemp", lambda **kw: orig_mkdtemp(**{**kw, "dir": tmp_path}))
    return disk, launched


def test_main_default_on_reexecs_under_creator_before_cloning(monkeypatch, tmp_path):
    disk = tmp_path / "source.dsk"
    disk.write_bytes(b"disk")
    ev = tmp_path / "ev"
    monkeypatch.delenv(native_nvram.HANDOFF_ENV, raising=False)
    monkeypatch.setitem(hilite._HOOKS, "clone_disk", lambda *a: pytest.fail("must not clone before wrap"))
    monkeypatch.setattr(hilite, "drive", lambda *a: pytest.fail("must not drive before wrap"))
    calls = []
    monkeypatch.setattr(
        native_nvram, "wrap",
        lambda argv, script, root: calls.append((argv, script, root)) or 5,
    )
    rc = hp.main(["--system", str(disk), "--artifacts", str(ev), "--", "--extra", "1"])
    assert rc == 5
    argv, script, root = calls[0]
    assert argv[-5:] == ["--artifacts", str(ev.resolve()), "--", "--extra", "1"]
    assert script.name == "run_hilite_persistence.py"
    assert root == ev.resolve() / "native-nvram"


def test_main_missing_or_refused_creator_is_unmeasured_without_cloning(monkeypatch, tmp_path, capsys):
    disk = tmp_path / "source.dsk"
    disk.write_bytes(b"disk")
    monkeypatch.delenv(native_nvram.HANDOFF_ENV, raising=False)
    monkeypatch.setitem(hilite._HOOKS, "clone_disk", lambda *a: pytest.fail("must not clone"))
    monkeypatch.setenv(native_nvram.CREATOR_ENV, str(tmp_path / "missing-creator"))
    assert hp.main(["--system", str(disk), "--artifacts", str(tmp_path / "ev1")]) == 3
    out1 = capsys.readouterr().out
    assert "HILITE-PERSISTENCE: UNMEASURED" in out1
    assert json.loads((tmp_path / "ev1/hilite-persistence.json").read_text())["verdict"] == "UNMEASURED"

    monkeypatch.setattr(native_nvram, "wrap", lambda *a: 2)
    assert hp.main(["--system", str(disk), "--artifacts", str(tmp_path / "ev2")]) == 3
    out2 = capsys.readouterr().out
    assert "HILITE-PERSISTENCE: UNMEASURED" in out2
    assert json.loads((tmp_path / "ev2/hilite-persistence.json").read_text())["verdict"] == "UNMEASURED"


def test_main_wire_off_without_negative_control_refuses_unmeasured(monkeypatch, tmp_path, capsys):
    disk = tmp_path / "source.dsk"
    disk.write_bytes(b"disk")
    ev = tmp_path / "ev"
    monkeypatch.delenv(native_nvram.HANDOFF_ENV, raising=False)
    monkeypatch.setitem(hilite._HOOKS, "clone_disk", lambda *a: pytest.fail("must not clone"))
    monkeypatch.setattr(native_nvram, "wrap", lambda *a: pytest.fail("must not wrap"))
    rc = hp.main(["--system", str(disk), "--artifacts", str(ev), "--native-nvram", "off"])
    assert rc == 3
    out = capsys.readouterr().out
    assert "HILITE-PERSISTENCE: UNMEASURED" in out
    assert "--negative-control" in out
    result = json.loads((ev / "hilite-persistence.json").read_text())
    assert result["verdict"] == "UNMEASURED"
    assert result["native_nvram"]["mode"] == "off"


def test_main_wire_off_with_negative_control_passes_on_revert_and_rejects_stray_wire(monkeypatch, tmp_path):
    monkeypatch.delenv(native_nvram.HANDOFF_ENV, raising=False)
    monkeypatch.setattr(native_nvram, "wrap", lambda *a: pytest.fail("must not wrap"))
    disk, launched = _stub_hilite_main(
        monkeypatch, tmp_path,
        boot_log_text="[READY] desktop settled\n[CUDA] authentic guest RESET acknowledged; unwinding CPU\n[READY] desktop settled\n",
        relaunch_log_text="[READY] desktop settled\n",
        restart_rgb=hp.BLACK_RGB, relaunch_rgb=hp.BLACK_RGB, initial_rgb=hp.BLACK_RGB,
    )
    ev = tmp_path / "ev-off"
    rc = hp.main(["--system", str(disk), "--artifacts", str(ev), "--native-nvram", "off", "--negative-control"])
    assert rc == 0
    assert len(launched) == 2
    for launch in launched:
        assert launch["store_witness"] is None
        assert launch["pass_fds"] == ()
        assert not any("NVRAM" in tok for tok in launch["command"])
    result = json.loads((ev / "hilite-persistence.json").read_text())
    assert result["verdict"] == "PASS"
    assert result["native_nvram"]["mode"] == "off"
    assert all(w["ok"] for w in result["native_nvram"]["witnesses"])

    # Stray [NVRAM-NATIVE-WIRE] on wire-off run must be rejected as UNMEASURED.
    ev2 = tmp_path / "ev-leak"
    disk2, _ = _stub_hilite_main(
        monkeypatch, tmp_path / "sub",
        boot_log_text="[NVRAM-NATIVE-WIRE] OWNER admitted generation=1\n[CUDA] authentic guest RESET acknowledged; unwinding CPU\n",
        relaunch_log_text="[READY] desktop settled\n",
        restart_rgb=hp.BLACK_RGB, relaunch_rgb=hp.BLACK_RGB, initial_rgb=hp.BLACK_RGB,
    )
    assert hp.main(["--system", str(disk2), "--artifacts", str(ev2), "--native-nvram", "off", "--negative-control"]) == 3


def test_main_wrapped_child_forwards_wire_and_enforces_witnesses(monkeypatch, tmp_path):
    boot_ok = (
        "[NVRAM-NATIVE-WIRE] OWNER admitted generation=1 raw-hardware carrier\n"
        "[CUDA] authentic guest RESET acknowledged; unwinding CPU\n"
        "[NVRAM-NATIVE-WIRE] RESTART reset to firmware phase; owner lock retained\n"
    )
    relaunch_ok = "[NVRAM-NATIVE-WIRE] OWNER admitted generation=1 raw-hardware carrier\n"
    disk, launched = _stub_hilite_main(
        monkeypatch, tmp_path,
        boot_log_text=boot_ok, relaunch_log_text=relaunch_ok,
        restart_rgb=GREEN_RGB, relaunch_rgb=GREEN_RGB,
    )
    lock_file = tmp_path / "lock"
    with lock_file.open("w+b") as lock:
        fd = fcntl.fcntl(lock.fileno(), fcntl.F_DUPFD_CLOEXEC, 64)
        native_args = ["--nvram-id", DEVICE, "--nvram-transition-fd", str(fd)]
        inputs = native_nvram.LaunchInputs(
            "on", ["NS_NVRAM_NATIVE_WIRE=1"], native_args, (fd,), DEVICE, tmp_path / "vm.sheepvm",
        )
        monkeypatch.setenv(native_nvram.HANDOFF_ENV, "{}")
        monkeypatch.setattr(native_nvram, "launch_inputs", lambda mode: inputs)
        monkeypatch.setattr(native_nvram, "store_witness", lambda _n: {"mode": "on", "ok": True, "readable": True})
        try:
            ev = tmp_path / "ev-on"
            rc = hp.main(["--system", str(disk), "--artifacts", str(ev)])
        finally:
            os.close(fd)
    assert rc == 0
    assert len(launched) == 2
    for launch in launched:
        assert launch["store_witness"] == "[NVRAM-NATIVE-WIRE] OWNER admitted"
        assert launch["pass_fds"] == (fd,)
        assert "NS_NVRAM_NATIVE_WIRE=1" in launch["env"]
        assert launch["command"][-len(native_args) - 2:] == ["--", "--", *native_args]
    result = json.loads((ev / "hilite-persistence.json").read_text())
    assert result["verdict"] == "PASS"
    assert result["native_nvram"]["device"] == DEVICE
    assert result["native_nvram"]["store"]["ok"] is True

    # Missing OWNER admitted in relaunch must fail closed as UNMEASURED even for Green.
    ev_missing = tmp_path / "ev-missing-owner"
    disk_m, _ = _stub_hilite_main(
        monkeypatch, tmp_path / "m",
        boot_log_text=boot_ok, relaunch_log_text="[READY] desktop settled\n",
        restart_rgb=GREEN_RGB, relaunch_rgb=GREEN_RGB,
    )
    with lock_file.open("w+b") as lock:
        fd = fcntl.fcntl(lock.fileno(), fcntl.F_DUPFD_CLOEXEC, 64)
        inputs = native_nvram.LaunchInputs(
            "on", ["NS_NVRAM_NATIVE_WIRE=1"], ["--nvram-id", DEVICE, "--nvram-transition-fd", str(fd)],
            (fd,), DEVICE, tmp_path / "vm.sheepvm",
        )
        monkeypatch.setattr(native_nvram, "launch_inputs", lambda mode: inputs)
        try:
            assert hp.main(["--system", str(disk_m), "--artifacts", str(ev_missing)]) == 3
        finally:
            os.close(fd)
    assert json.loads((ev_missing / "hilite-persistence.json").read_text())["verdict"] == "UNMEASURED"

    # Readable invalid stopped Store must fail (exit 1); unreadable must be UNMEASURED (exit 3).
    for store_res, expected_rc in (
        ({"mode": "on", "ok": False, "readable": True, "reason": "no selected bank"}, 1),
        ({"mode": "on", "ok": False, "readable": False, "reason": "Store unreadable"}, 3),
    ):
        ev_s = tmp_path / f"ev-store-{expected_rc}"
        disk_s, _ = _stub_hilite_main(
            monkeypatch, tmp_path / f"s-{expected_rc}",
            boot_log_text=boot_ok, relaunch_log_text=relaunch_ok,
            restart_rgb=GREEN_RGB, relaunch_rgb=GREEN_RGB,
        )
        with lock_file.open("w+b") as lock:
            fd = fcntl.fcntl(lock.fileno(), fcntl.F_DUPFD_CLOEXEC, 64)
            inputs = native_nvram.LaunchInputs(
                "on", ["NS_NVRAM_NATIVE_WIRE=1"], ["--nvram-id", DEVICE, "--nvram-transition-fd", str(fd)],
                (fd,), DEVICE, tmp_path / "vm.sheepvm",
            )
            monkeypatch.setattr(native_nvram, "launch_inputs", lambda mode: inputs)
            monkeypatch.setattr(native_nvram, "store_witness", lambda _n, _r=store_res: _r)
            try:
                assert hp.main(["--system", str(disk_s), "--artifacts", str(ev_s)]) == expected_rc
            finally:
                os.close(fd)


def test_main_caller_owned_trailing_handoff_bypasses_wrap_and_requires_witness(monkeypatch, tmp_path):
    monkeypatch.delenv(native_nvram.HANDOFF_ENV, raising=False)
    monkeypatch.setattr(native_nvram, "wrap", lambda *a: pytest.fail("caller-owned must not wrap"))
    monkeypatch.setattr(native_nvram, "launch_inputs", lambda *a: pytest.fail("caller-owned must not call launch_inputs"))
    boot_ok = (
        "[NVRAM-NATIVE-WIRE] OWNER admitted generation=1 raw-hardware carrier\n"
        "[CUDA] authentic guest RESET acknowledged; unwinding CPU\n"
        "[NVRAM-NATIVE-WIRE] RESTART reset to firmware phase; owner lock retained\n"
    )
    relaunch_ok = "[NVRAM-NATIVE-WIRE] OWNER admitted generation=1 raw-hardware carrier\n"
    disk, launched = _stub_hilite_main(
        monkeypatch, tmp_path,
        boot_log_text=boot_ok, relaunch_log_text=relaunch_ok,
        restart_rgb=GREEN_RGB, relaunch_rgb=GREEN_RGB,
    )
    lock_file = tmp_path / "lock"
    with lock_file.open("w+b") as lock:
        fd = fcntl.fcntl(lock.fileno(), fcntl.F_DUPFD_CLOEXEC, 64)
        ev = tmp_path / "ev-caller"
        try:
            rc = hp.main([
                "--system", str(disk), "--artifacts", str(ev),
                "--", "--nvram-id", DEVICE, "--nvram-transition-fd", str(fd),
            ])
        finally:
            os.close(fd)
    assert rc == 0
    assert launched[0]["store_witness"] == "[NVRAM-NATIVE-WIRE] OWNER admitted"
    assert launched[0]["pass_fds"] == (fd,)
    assert launched[0]["emulator_args"] == ["--nvram-id", DEVICE, "--nvram-transition-fd", str(fd)]

    # Missing OWNER admitted on caller-owned wire-on run fails closed as UNMEASURED.
    ev_bad = tmp_path / "ev-caller-bad"
    disk2, _ = _stub_hilite_main(
        monkeypatch, tmp_path / "c2",
        boot_log_text="[CUDA] authentic guest RESET acknowledged; unwinding CPU\n",
        relaunch_log_text=relaunch_ok,
        restart_rgb=GREEN_RGB, relaunch_rgb=GREEN_RGB,
    )
    with lock_file.open("w+b") as lock:
        fd = fcntl.fcntl(lock.fileno(), fcntl.F_DUPFD_CLOEXEC, 64)
        try:
            assert hp.main([
                "--system", str(disk2), "--artifacts", str(ev_bad),
                "--", "--nvram-id", DEVICE, "--nvram-transition-fd", str(fd),
            ]) == 3
        finally:
            os.close(fd)


def test_main_embedded_caller_wire_off_ignores_legacy_handoff(monkeypatch, tmp_path):
    disk = tmp_path / "source.dsk"
    disk.write_bytes(b"disk")
    monkeypatch.setenv(
        native_nvram.HANDOFF_ENV,
        json.dumps({"schema": 1, "bundle": str(tmp_path / "vm.sheepvm"), "device": None, "engine_args": []}),
    )
    monkeypatch.setattr(native_nvram, "wrap", lambda *a: pytest.fail("embedded caller must not wrap"))
    monkeypatch.setattr(native_nvram, "launch_inputs", lambda *a: pytest.fail("embedded caller must not call launch_inputs"))
    monkeypatch.setitem(hilite._HOOKS, "clone_disk", lambda src, dst: dst.write_bytes(src.read_bytes()))
    monkeypatch.setitem(hilite._HOOKS, "selected_profile", lambda _d: "newworld-native-product-v0228")
    monkeypatch.setattr(hilite.vnc_driver, "shutdown", lambda: None)

    def fake_driver(run):
        run.result["stage_complete"] = True

    rc = hilite.main(
        ["--system", str(disk), "--artifacts", str(tmp_path / "ev"), "--env", "NS_NVRAM_NATIVE_WIRE=0"],
        observer=SimpleNamespace(),
        driver=fake_driver,
        result_judge=lambda res, **_kw: ("PASS" if res.get("stage_complete") else "UNMEASURED", []),
    )
    assert rc == 0


def test_finder_shutdown_select_preparks_and_uses_menu_kw_when_supported():
    calls: list[tuple[object, ...]] = []

    class _KwVnc:
        def move(self, x: int, y: int, settle: float = 0.2) -> None:
            calls.append(("move", x, y, settle))

        def menu_select(
            self, menu_x: int, item_x: int, item_y: int, *, menu_y: int = 10, settle: float = 0.4,
        ) -> None:
            calls.append(("menu_select", menu_x, item_x, item_y, menu_y, settle))

    hilite._finder_shutdown_select(_KwVnc(), item_y=124, confirm=lambda: True, timeout=5.0, settle=0.01)
    assert calls == [
        ("move", 247, 0, 1.5),
        ("menu_select", 247, 260, 124, 4, 1.2),
    ]


def test_hilite_restart_proof_helpers_accept_pmu_markers(tmp_path):
    old_dir = tmp_path / "run1"
    log_a = tmp_path / "a.log"
    launcher = f"SLOT=1 RUNDIR={old_dir} EXIT=75 TIMED_OUT=0\n{hilite.SHEEP_RESTART}\n"
    pmu_ack = "[PMU] authentic guest RESET acknowledged"
    pmu_unwind = "[PMU] authentic guest RESET acknowledged; unwinding CPU"

    assert all(hp.restart_proof(pmu_ack + "\n", launcher, old_dir).values())
    full = f"boot\n{pmu_unwind}\n{hilite.READY}\n{hilite.SYSV_922}\n"
    gen1 = full.index(pmu_unwind) + len(pmu_unwind) + 1
    assert all(hilite.same_pid_restart_proof(full, 0, gen1, log_a, log_a, True).values())
    assert not hilite.same_pid_restart_proof(
        f"{pmu_ack}\n{hilite.READY}\n{hilite.SYSV_922}\n", 0, len(pmu_ack) + 1, log_a, log_a, True,
    )["in_process_unwind"]


def test_finder_shutdown_select_uses_visual_select_and_menu_x():
    calls: list[tuple[object, ...]] = []

    class _VisualVnc:
        def move(self, x: int, y: int, settle: float = 0.2) -> None:
            calls.append(("move", x, y, settle))

        def menu_select(
            self, menu_x: int, item_x: int, item_y: int, *, menu_y: int = 10, settle: float = 0.4,
        ) -> None:
            calls.append(("menu_select", menu_x, item_x, item_y, menu_y, settle))

    def _visual_select() -> bool:
        calls.append(("visual_select",))
        return True

    hilite._finder_shutdown_select(
        _VisualVnc(),
        item_y=124,
        confirm=lambda: True,
        timeout=5.0,
        settle=0.01,
        menu_x=251,
        visual_select=_visual_select,
    )
    assert calls == [
        ("move", 251, 0, 2.0),
        ("visual_select",),
    ]


def test_finder_shutdown_select_falls_back_to_fixed_row_when_visual_select_returns_fallback():
    calls: list[tuple[object, ...]] = []

    class _FallbackVnc:
        def move(self, x: int, y: int, settle: float = 0.2) -> None:
            calls.append(("move", x, y, settle))

        def menu_select(
            self, menu_x: int, item_x: int, item_y: int, *, menu_y: int = 10, settle: float = 0.4,
        ) -> None:
            calls.append(("menu_select", menu_x, item_x, item_y, menu_y, settle))

    visual_calls = {"n": 0}

    def _failing_visual() -> str:
        visual_calls["n"] += 1
        return "fallback"

    hilite._finder_shutdown_select(
        _FallbackVnc(),
        item_y=124,
        confirm=lambda: sum(1 for c in calls if c[0] == "menu_select") >= 2,
        timeout=5.0,
        settle=0.01,
        menu_x=247,
        visual_select=_failing_visual,
    )
    assert visual_calls["n"] == 1
    assert calls == [
        ("move", 247, 0, 2.0),
        ("menu_select", 247, 260, 124, 4, 1.2),
        ("move", 247, 0, 1.5),
        ("menu_select", 247, 260, 124, 4, 1.2),
    ]


def test_finder_shutdown_select_retries_visually_without_fixed_row_fallback(monkeypatch):
    calls: list[tuple[object, ...]] = []
    monkeypatch.setattr(hilite.time, "sleep", lambda _s: None)

    class _RetryVnc:
        def move(self, x: int, y: int, settle: float = 0.2) -> None:
            calls.append(("move", x, y, settle))

        def menu_select(
            self, menu_x: int, item_x: int, item_y: int, *, menu_y: int = 10, settle: float = 0.4,
        ) -> None:
            raise AssertionError("retry must not fall back to fixed-row menu_select")

    outcomes = iter(["retry", "done"])

    def _visual_retry() -> str:
        outcome = next(outcomes)
        calls.append(("visual_select", outcome))
        return outcome

    hilite._finder_shutdown_select(
        _RetryVnc(),
        item_y=124,
        confirm=lambda: ("visual_select", "done") in calls,
        timeout=5.0,
        settle=0.01,
        menu_x=247,
        visual_select=_visual_retry,
    )
    assert calls == [
        ("move", 247, 0, 2.0),
        ("visual_select", "retry"),
        ("move", 247, 0, 2.0),
        ("visual_select", "done"),
    ]


def test_select_color_resets_overshot_offset_when_drag_cancels(monkeypatch, tmp_path):
    class _OvershootCancelGuest(FakeGuest):
        def held_menu_review_select(self, x, y, path, review, settle=1.5):
            self.frames.append(path)
            left, top, right, bottom = review(path)
            dy = (top + bottom) // 2 - y
            self.drags.append(dy)
            if self.selected == 6 and dy == -80:
                self.selected = 2  # initial slow drag falls one row short -> offset = +16
            elif self.selected == 2 and dy == -32:
                pass  # offset drag overshoots above item 1 and cancels -> stays on 2
            elif self.selected == 2 and dy == -16:
                self.selected = 1  # after offset resets to 0.0, unshifted -16 hits item 1

    guest = _OvershootCancelGuest(selected=6)
    entry = _run(guest, monkeypatch, tmp_path).select_color("Azul")
    assert entry["converged"] and guest.selected == 1
    assert guest.drags == [-80, -32, -16]


def test_run_shutdown_re_raises_held_menu_cleanup_error_without_sigusr1(monkeypatch, tmp_path):
    run = hp.Run.__new__(hp.Run)
    run.boot_log = tmp_path / "boot.log"
    run.boot_log.write_text("", encoding="utf-8")
    run.vnc = SimpleNamespace()
    run.proc = SimpleNamespace(poll=lambda: None)
    run.log = lambda *a, **k: None
    run.special_y = lambda *a, **k: 140
    monkeypatch.setattr(
        hilite,
        "_finder_shutdown_select",
        lambda *a, **k: (_ for _ in ()).throw(hilite.vnc_driver.HeldMenuCleanupError("button down")),
    )
    monkeypatch.setattr(
        hilite.os,
        "kill",
        lambda *_a, **_k: (_ for _ in ()).throw(AssertionError("must not fall back to SIGUSR1")),
    )
    with pytest.raises(hilite.vnc_driver.HeldMenuCleanupError, match="button down"):
        run.shutdown("boot")


def test_select_color_cancels_delayed_color_picker_after_initial_appearance_poll(monkeypatch, tmp_path):
    guest = FakeGuest(selected=10)
    picker_polls = {"polls_left": 0, "open": False, "first": True}
    real_drag = guest.held_menu_review_select

    def drag(*a, **k):
        if picker_polls["first"]:
            picker_polls.update(first=False, polls_left=1, open=True)
            guest.drags.append(None)
            return
        real_drag(*a, **k)

    keys = []
    guest.held_menu_review_select = drag
    guest.key = lambda name: (keys.append(name), picker_polls.update(open=False, polls_left=0))
    base = guest.snapshot

    def DelayedPickerSnapshot():
        if picker_polls["polls_left"] > 0:
            picker_polls["polls_left"] -= 1
            return base()
        if picker_polls["open"]:
            return snap(title="Color Picker")
        return base()

    guest.snapshot = DelayedPickerSnapshot
    entry = _run(guest, monkeypatch, tmp_path).select_color("Green")
    assert keys == ["esc"] and entry["converged"] and guest.selected == 3
