"""Offline pytest contracts and negative controls for run_input_ux_922 (Issue #205 S3)."""
from __future__ import annotations

import os
import pytest

import run_input_ux_922 as runner
from sse2e import uidump


def _make_snapshot(
    *,
    owner: str,
    front_title: str,
    front_is_dialog: bool,
    buttons: list[str] | None = None,
    bg_windows: list[dict] | None = None,
) -> uidump.Snapshot:
    items = []
    for idx, label in enumerate(buttons or [], start=1):
        items.append(
            {
                "index": idx,
                "type": "button",
                "text": label,
                "enabled": True,
                "hidden": False,
                "actionable": True,
                "default": idx == 1,
                "rect": {"left": 260, "top": 80, "right": 340, "bottom": 102},
            }
        )
    bounds = {"top": 48, "left": 48, "bottom": 416, "right": 592}
    windows = [
        {
            "index": 0,
            "title": front_title,
            "visible": True,
            "suspect": False,
            "isDialog": front_is_dialog,
            "modality": "modal" if front_is_dialog else "document",
            "contentBounds": bounds,
            "structBounds": bounds,
            "items": items,
        }
    ]
    for w in bg_windows or []:
        w.setdefault("contentBounds", bounds)
        w.setdefault("structBounds", bounds)
        windows.append(w)
    return uidump.Snapshot(
        {
            "sysVersion": "0x0922",
            "frontWindowIndex": 0,
            "modalActive": front_is_dialog,
            "frontWindowIsDialogRecord": front_is_dialog,
            "uiOwnership": {
                "status": "QUALIFIED",
                "reason": "stable-foreground",
                "process": {"name": owner},
            },
            "windows": windows,
        }
    )


class TestAlertOwnershipAndJournals:
    def test_foreground_modal_owned_by_game_passes(self):
        snap = _make_snapshot(
            owner="InputUxProbe",
            front_title="Alert",
            front_is_dialog=True,
            buttons=["OK"],
        )
        verdict = runner.verify_alert_ownership(snap, "InputUxProbe", expect_modal=True)
        assert verdict["owner"] == "InputUxProbe"
        assert verdict["awaiting_input"] is True
        assert verdict["buttons"] == ["OK"]

    def test_background_dialog_leaves_foreground_game_non_modal(self):
        bg_dialog = {
            "index": 1,
            "title": "BgDialogAlert",
            "visible": True,
            "suspect": False,
            "isDialog": True,
            "modality": "modal",
            "items": [
                {
                    "index": 1,
                    "type": "button",
                    "text": "OK",
                    "enabled": True,
                    "hidden": False,
                    "actionable": True,
                    "rect": {"left": 220, "top": 72, "right": 300, "bottom": 94},
                }
            ],
        }
        snap = _make_snapshot(
            owner="InputUxProbe",
            front_title="InputUxGame",
            front_is_dialog=False,
            bg_windows=[bg_dialog],
        )
        verdict = runner.verify_alert_ownership(snap, "InputUxProbe", expect_modal=False)
        assert verdict["awaiting_input"] is False
        assert verdict["reason"] == "front-window-not-a-dialog"
        # Negative control: expecting a modal when only a background dialog exists MUST fail.
        with pytest.raises(RuntimeError, match="expected blocking modal"):
            runner.verify_alert_ownership(snap, "InputUxProbe", expect_modal=True)

    def test_wrong_foreground_owner_refused(self):
        snap = _make_snapshot(
            owner="BgDialogProbe",
            front_title="BgDialogAlert",
            front_is_dialog=True,
            buttons=["OK"],
        )
        with pytest.raises(RuntimeError, match="foreground owner mismatch"):
            runner.verify_alert_ownership(snap, "InputUxProbe", expect_modal=True)

    def test_score_alert_capture_journals_clean_and_mutants(self):
        clean_probe = "\n".join(
            [
                "READY mode=alert-capture nonce=abc cursor=300,200",
                "PASS ALERT_DISMISSED tag=rel_capture item=1 alert_calls=1 pre_moves=4 pre_dx=32 pre_dy=16 ticks=42 stray_mousedown=0 front_self=1 cursor=310,210",
                "PASS MOTION_RESUME moves=6 dx_abs=72 dy_abs=36 front_self=1 cursor=382,174",
                "PASS ALERT_DISMISSED tag=abs_control item=1 alert_calls=1 pre_moves=0 pre_dx=0 pre_dy=0 ticks=20 stray_mousedown=0 front_self=1 cursor=310,210",
                "PASS ALERT_DISMISSED tag=kbd_control item=1 alert_calls=1 pre_moves=0 pre_dx=0 pre_dy=0 ticks=10 stray_mousedown=0 front_self=1 cursor=310,210",
                "PASS BG_DIALOG_MOTION moves=6 dx_abs=60 dy_abs=36 front_self=1 cursor=360,236",
                "SUMMARY mode=alert-capture alerts=3 done=1",
            ]
        )
        clean_bg = "PASS BG_DIALOG_STATUS ok_clicks=0 win_clicks=0 alive_ticks=500 exit=key_q\n"
        scored = runner.score_alert_capture_journals(clean_probe, clean_bg)
        assert set(scored["alerts"]) == {"rel_capture", "abs_control", "kbd_control"}

        # Mutant 1: stray click leaks into game window after dismissal.
        with pytest.raises(RuntimeError, match="stray mouseDown"):
            runner.score_alert_capture_journals(
                clean_probe.replace("stray_mousedown=0", "stray_mousedown=1", 1), clean_bg
            )

        # Mutant 2: motion fails to resume after dismissal.
        with pytest.raises(RuntimeError, match="resumed motion was zero"):
            runner.score_alert_capture_journals(
                clean_probe.replace("moves=6 dx_abs=72 dy_abs=36", "moves=0 dx_abs=0 dy_abs=0"),
                clean_bg,
            )

        # Mutant 3: background dialog received a click.
        with pytest.raises(RuntimeError, match="background dialog received unexpected clicks"):
            runner.score_alert_capture_journals(
                clean_probe, clean_bg.replace("ok_clicks=0", "ok_clicks=1")
            )


class TestCursorLatencyContract:
    def test_parse_stats_and_trace(self):
        assert runner.parse_present_frames("blocks=10 present_frames=421 ready=true") == 421
        with pytest.raises(RuntimeError, match="present_frames="):
            runner.parse_present_frames("blocks=10 ready=true")

        log = (
            "[SDL-CURSOR] #1 100,100 -> 120,115 delta=20,15\n"
            "unrelated line\n"
            "[SDL-CURSOR] #2 120,115 -> 140,115 delta=20,0\n"
        )
        rows = runner.parse_sdl_cursor_trace(log)
        assert len(rows) == 2
        assert rows[0]["x"] == 120 and rows[1]["dx"] == 20

    def test_summarize_latency_requires_visible_witness(self):
        samples = [
            {
                "guest_updated": True,
                "guest_latency_ms": 12.0,
                "visible_updated": True,
                "visible_latency_ms": 18.0,
                "stale_frames": 0,
            },
            {
                "guest_updated": True,
                "guest_latency_ms": 16.0,
                "visible_updated": True,
                "visible_latency_ms": 24.0,
                "stale_frames": 1,
            },
            {
                "guest_updated": True,
                "guest_latency_ms": 20.0,
                "visible_updated": True,
                "visible_latency_ms": 30.0,
                "stale_frames": 0,
            },
        ]
        summary = runner.summarize_latency_samples(samples, require_visible_witness=True)
        assert summary["count"] == 3
        assert summary["guest_p50_ms"] == 16.0
        assert summary["visible_p50_ms"] == 24.0
        assert summary["stale_frames_max"] == 1

        # Negative control: missing host-visible cursor witness MUST fail.
        broken = [dict(samples[0]), dict(samples[1], visible_updated=False, visible_latency_ms=None)]
        with pytest.raises(RuntimeError, match="host-visible cursor witness missing"):
            runner.summarize_latency_samples(broken, require_visible_witness=True)


class TestCommandPeriodCancelContract:
    def test_authorized_cancel_sequence_and_release(self):
        events: list[tuple[int, int]] = []
        polls = {"n": 0}

        def check_canceled() -> bool:
            polls["n"] += 1
            return polls["n"] >= 2

        res = runner.send_command_period_cancel(
            send_key=lambda code, down: events.append((code, down)),
            read_foreground_owner=lambda: "InputUxProbe",
            check_canceled=check_canceled,
            expected_owner="InputUxProbe",
            timeout_s=1.0,
            hold_s=0.0,
            poll_interval_s=0.0,
            sleep_fn=lambda _: None,
        )
        assert res.status == "CANCELED"
        assert res.keys_sent == (
            (runner.MAC_KEY_COMMAND, 1),
            (runner.MAC_KEY_PERIOD, 1),
            (runner.MAC_KEY_PERIOD, 0),
            (runner.MAC_KEY_COMMAND, 0),
        )

    def test_wrong_target_refusal_sends_zero_keys(self):
        events: list[tuple[int, int]] = []
        res = runner.send_command_period_cancel(
            send_key=lambda code, down: events.append((code, down)),
            read_foreground_owner=lambda: "Finder",
            check_canceled=lambda: True,
            expected_owner="InputUxProbe",
            hold_s=0.0,
            sleep_fn=lambda _: None,
        )
        assert res.status == "WRONG_TARGET"
        assert events == []

    def test_takeover_mid_chord_releases_command_and_skips_period(self):
        events: list[tuple[int, int]] = []
        takeover_checks = {"n": 0}

        def takeover() -> bool:
            takeover_checks["n"] += 1
            # First check (before Command down) is False; second check (after Command down) is True.
            return takeover_checks["n"] >= 2

        res = runner.send_command_period_cancel(
            send_key=lambda code, down: events.append((code, down)),
            read_foreground_owner=lambda: "InputUxProbe",
            check_canceled=lambda: False,
            expected_owner="InputUxProbe",
            hold_s=0.0,
            takeover_check=takeover,
            sleep_fn=lambda _: None,
        )
        assert res.status == "TAKEOVER_ABORT"
        # Command down MUST be paired with Command up, and Period MUST NOT be pressed.
        assert events == [
            (runner.MAC_KEY_COMMAND, 1),
            (runner.MAC_KEY_COMMAND, 0),
        ]

    def test_non_polling_timeout_still_releases_both_keys(self):
        events: list[tuple[int, int]] = []
        now = {"t": 0.0}

        def fake_clock() -> float:
            return now["t"]

        def fake_sleep(dt: float) -> None:
            now["t"] += max(dt, 0.25)

        res = runner.send_command_period_cancel(
            send_key=lambda code, down: events.append((code, down)),
            read_foreground_owner=lambda: "InputUxProbe",
            check_canceled=lambda: False,
            expected_owner="InputUxProbe",
            timeout_s=0.5,
            hold_s=0.0,
            poll_interval_s=0.1,
            sleep_fn=fake_sleep,
            clock_fn=fake_clock,
        )
        assert res.status == "CANCEL_TIMEOUT"
        assert events == [
            (runner.MAC_KEY_COMMAND, 1),
            (runner.MAC_KEY_PERIOD, 1),
            (runner.MAC_KEY_PERIOD, 0),
            (runner.MAC_KEY_COMMAND, 0),
        ]

    def test_score_cmd_period_journal_clean_and_mutants(self):
        clean = "\n".join(
            [
                "READY mode=cmd-period-cancel nonce=abc front_self=1",
                "PASS RESPONSIVE_CANCEL canceled=1 elapsed_ticks=8 cmd_still_down=0 period_still_down=0",
                "PASS MODIFIER_RELEASE key=k cmd_mod=0 cmd_key=0 period_key=0",
                "PASS NONPOLL_FINISHED polled_during_spin=0 spin_ticks=300",
                "PASS POST_TIMEOUT_CLEAN key=m cmd_mod=0 cmd_key=0 period_key=0",
                "SUMMARY mode=cmd-period-cancel responsive=1 nonpoll=1 done=1",
            ]
        )
        scored = runner.score_cmd_period_journal(clean)
        assert scored["responsive_cancel"]["canceled"] == "1"

        # Mutant: stuck Command modifier on follow-up key.
        with pytest.raises(RuntimeError, match="stuck modifier"):
            runner.score_cmd_period_journal(clean.replace("key=k cmd_mod=0", "key=k cmd_mod=1"))

        # Mutant: stuck modifier after timeout negative control.
        with pytest.raises(RuntimeError, match="stuck modifier after timeout"):
            runner.score_cmd_period_journal(clean.replace("key=m cmd_mod=0", "key=m cmd_mod=1"))


class TestKbdRestart207Contract:
    def test_score_kbd_restart_207_clean_and_mutants(self):
        clean = "\n".join(
            [
                "READY mode=kbd-restart-207 nonce=abc button_down=0 keys_down=0 kchr=0 cursor=300,200",
                "PASS TYPED_WORD text=Abc len=3 any_cmd=0 any_ctrl=0",
                "PASS TYPED_WORD text=Def len=3 any_cmd=0 any_ctrl=0",
                "PASS TYPED_WORD text=Ghi len=3 any_cmd=0 any_ctrl=0",
                "PASS DUAL_CTRL_CHECK ctrl_mod=1 lctrl=1 rctrl=1 char=0x03",
                "PASS DUAL_CTRL_CHECK ctrl_mod=1 lctrl=0 rctrl=1 char=0x03",
                "PASS DUAL_CTRL_CHECK ctrl_mod=0 lctrl=0 rctrl=0 char=0x63",
                "PASS REL_MOTION moves=5 dx_abs=50 dy_abs=30 button_down=0 cursor=350,230",
                "SUMMARY mode=kbd-restart-207 done=1",
                "READY mode=kbd-restart-207 nonce=abc button_down=0 keys_down=0 kchr=0 cursor=320,240",
                "PASS REL_MOTION moves=5 dx_abs=50 dy_abs=30 button_down=0 cursor=270,270",
                "SUMMARY mode=kbd-restart-207 done=1",
            ]
        )
        scored = runner.score_kbd_restart_207_journal(clean)
        assert len(scored["typed_words"]) == 3
        assert len(scored["dual_ctrl"]) == 3

        # Mutant 1: releasing left Control drops Control while right Control is still held.
        with pytest.raises(RuntimeError, match="Control dropped early"):
            runner.score_kbd_restart_207_journal(
                clean.replace(
                    "PASS DUAL_CTRL_CHECK ctrl_mod=1 lctrl=0 rctrl=1",
                    "PASS DUAL_CTRL_CHECK ctrl_mod=0 lctrl=0 rctrl=1",
                )
            )

        # Mutant 2: stale held button survives same-PID Restart into Gen 1.
        with pytest.raises(RuntimeError, match="stale held inputs after Restart"):
            runner.score_kbd_restart_207_journal(
                clean.replace(
                    "READY mode=kbd-restart-207 nonce=abc button_down=0 keys_down=0 kchr=0 cursor=320,240",
                    "READY mode=kbd-restart-207 nonce=abc button_down=1 keys_down=0 kchr=0 cursor=320,240",
                )
            )


class TestCocoaWindowLiveContract:
    def test_parse_mouse_capture_events(self):
        log = "\n".join(
            [
                "[input] mouse capture=ON source=rpc",
                "[RPC] unrelated",
                "[input] mouse capture=OFF source=focus-lost",
                "[input] mouse capture=ON source=rpc",
                "[input] mouse capture=OFF source=rpc",
            ]
        )
        parsed = runner.parse_mouse_capture_events(log)
        assert parsed == [
            {"state": "ON", "source": "rpc"},
            {"state": "OFF", "source": "focus-lost"},
            {"state": "ON", "source": "rpc"},
            {"state": "OFF", "source": "rpc"},
        ]

    def test_score_cocoa_window_live_clean_and_mutants(self):
        clean_focus = {
            "input_provenance": runner.COCOA_DECOY_PROVENANCE,
            "initial_grab_on": True,
            "focus_lost_event": {"event": "focus_changed", "seq": 2, "focused": False},
            "focus_lost_ungrab": True,
            "refocus_event": {"event": "focus_changed", "seq": 3, "focused": True},
            "regrab_count_after_refocus": 0,
            "explicit_regrab_on": True,
            "final_capture_released": True,
        }
        clean_takeover = {
            "input_provenance": runner.MACOS_OS_INPUT_PROVENANCE,
            "dialog_takeover": {
                "status": "TAKEOVER_ABORT",
                "keys_sent": [[runner.MAC_KEY_COMMAND, 1], [runner.MAC_KEY_COMMAND, 0]],
            },
            "dialog_user_input_event": {
                "event": "user_input_observed",
                "seq": 5,
                "kind": "keyboard",
            },
            "plain_period_kept_dialog_open": True,
            "main_window_takeover": {
                "status": "TAKEOVER_ABORT",
                "keys_sent": [[runner.MAC_KEY_COMMAND, 1], [runner.MAC_KEY_COMMAND, 0]],
            },
            "main_window_user_input_event": {
                "event": "user_input_observed",
                "seq": 8,
                "kind": "keyboard",
            },
        }
        clean_journal = "\n".join(
            [
                "READY mode=cmd-period-cancel nonce=abc front_self=1",
                "PASS RESPONSIVE_CANCEL canceled=1 elapsed_ticks=9 cmd_still_down=0 period_still_down=0",
                "PASS MODIFIER_RELEASE key=k cmd_mod=0 cmd_key=0 period_key=0",
                "SUMMARY mode=cmd-period-cancel responsive=1 nonpoll=0 done=1",
            ]
        )
        scored = runner.score_cocoa_window_live(clean_focus, clean_takeover, clean_journal)
        assert scored["focus_steal_verified"] is True
        assert scored["takeover_verified"] is True

        # Mutant 1: focus-lost ungrab missing.
        with pytest.raises(RuntimeError, match="mouse capture=OFF source=focus-lost"):
            runner.score_cocoa_window_live(
                {**clean_focus, "focus_lost_ungrab": False}, clean_takeover, clean_journal
            )

        # Mutant 2: capture auto-regrabbed on window refocus.
        with pytest.raises(RuntimeError, match="auto-regrabbed"):
            runner.score_cocoa_window_live(
                {**clean_focus, "regrab_count_after_refocus": 1}, clean_takeover, clean_journal
            )

        # Mutant 2b: refocus_event missing.
        with pytest.raises(RuntimeError, match="focus_changed\\(focused=true\\) on refocus"):
            runner.score_cocoa_window_live(
                {**clean_focus, "refocus_event": None}, clean_takeover, clean_journal
            )

        # Mutant 3: OS-level takeover failed to send compensating Command key-up.
        with pytest.raises(RuntimeError, match="compensating Command release"):
            runner.score_cocoa_window_live(
                clean_focus,
                {
                    **clean_takeover,
                    "dialog_takeover": {
                        "status": "TAKEOVER_ABORT",
                        "keys_sent": [[runner.MAC_KEY_COMMAND, 1]],
                    },
                },
                clean_journal,
            )

        # Mutant 4: stuck Command modifier let plain Period cancel dialog.
        with pytest.raises(RuntimeError, match="Command modifier remained stuck"):
            runner.score_cocoa_window_live(
                clean_focus,
                {**clean_takeover, "plain_period_kept_dialog_open": False},
                clean_journal,
            )

        # Mutant 5: stuck Command modifier on follow-up plain key 'k'.
        with pytest.raises(RuntimeError, match="stuck Command modifier"):
            runner.score_cocoa_window_live(
                clean_focus,
                clean_takeover,
                clean_journal.replace("key=k cmd_mod=0", "key=k cmd_mod=1"),
            )

        # Mutant 6: missing macos-os-input provenance label.
        with pytest.raises(RuntimeError, match="macos-os-input provenance"):
            runner.score_cocoa_window_live(
                clean_focus,
                {**clean_takeover, "input_provenance": "human-usb-mouse"},
                clean_journal,
            )

    def test_read_line_with_timeout_returns_ready_line_and_times_out_on_stall(self):
        # Clean line arrives immediately.
        r_fd, w_fd = os.pipe()
        try:
            os.write(w_fd, b"READY pid=4242\n")
            with os.fdopen(r_fd, "r", encoding="utf-8", closefd=False) as reader:
                assert runner._read_line_with_timeout(reader, timeout=1.0).strip() == "READY pid=4242"
        finally:
            os.close(r_fd)
            os.close(w_fd)

        # Stalled pipe with zero bytes times out cleanly instead of blocking forever.
        r_fd, w_fd = os.pipe()
        try:
            with os.fdopen(r_fd, "r", encoding="utf-8", closefd=False) as reader:
                with pytest.raises(TimeoutError, match="timed out"):
                    runner._read_line_with_timeout(reader, timeout=0.05)
        finally:
            os.close(r_fd)
            os.close(w_fd)

        # Partial output without a trailing newline also times out cleanly.
        r_fd, w_fd = os.pipe()
        try:
            os.write(w_fd, b"READY")
            with os.fdopen(r_fd, "r", encoding="utf-8", closefd=False) as reader:
                with pytest.raises(TimeoutError, match="timed out"):
                    runner._read_line_with_timeout(reader, timeout=0.05)
        finally:
            os.close(r_fd)
            os.close(w_fd)
