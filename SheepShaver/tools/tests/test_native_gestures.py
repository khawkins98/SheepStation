#!/usr/bin/env python3
"""Offline unit, wire-contract, portability-audit, and mutant-kill tests for #228."""
from __future__ import annotations

import json
import os
from pathlib import Path
import re
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import unittest

REPO_ROOT = Path(__file__).resolve().parents[3]
SHAVER = REPO_ROOT / "SheepShaver"
sys.path.insert(0, str(SHAVER / "e2e"))

from sse2e import console_frame, rpc  # noqa: E402
from run_native_gestures_922 import parse_gesture_journal, _summarize_strokes  # noqa: E402

PROBE_DIR = SHAVER / "tools" / "guest-gesture-probe"
PROBE_SRC = PROBE_DIR / "guest_gesture_probe.c"
INPUT_GESTURE_H = SHAVER / "src" / "include" / "input_gesture.h"
TEST_INPUT_GESTURE_CPP = SHAVER / "src" / "machine" / "tests" / "test_input_gesture.cpp"
USB_HID_MOUSE_H = SHAVER / "src" / "include" / "usb_hid_mouse.h"
VIDEO_SDL3_CPP = SHAVER / "src" / "SDL" / "video_sdl3.cpp"
RPC_SERVER_CPP = SHAVER / "src" / "Unix" / "rpc_server.cpp"
MCP_TOOLS_RS = REPO_ROOT / "SheepStation" / "core" / "src" / "mcp" / "tools.rs"

FORBIDDEN_PROBE_PATTERNS = (
    r"\b0xfe67\b",
    r"\b0x2860\b",
    r"\b0x2864\b",
    r"guest-tools-launcher",
    r"testbench_report\.h",
    r"testbench_io\.h",
    r"\b__asm__\b",
    r"\basm\s*\(",
    r"OP_DEBUG_STR",
    r"SHEEPSTATION-TESTBENCH",
)


def audit_probe_source(text: str) -> list[str]:
    hits: list[str] = []
    for pat in FORBIDDEN_PROBE_PATTERNS:
        if re.search(pat, text, flags=re.IGNORECASE):
            hits.append(pat)
    return hits


def _recv_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError("peer closed")
        buf.extend(chunk)
    return bytes(buf)


def _read_rpc_request(sock: socket.socket) -> tuple[int, list[tuple[int, int | str]]]:
    start, method = struct.unpack("!2i", _recv_exact(sock, 8))
    assert start == rpc.RPC_MESSAGE_START
    args: list[tuple[int, int | str]] = []
    while True:
        tag = struct.unpack("!i", _recv_exact(sock, 4))[0]
        if tag == rpc.RPC_MESSAGE_END:
            return method, args
        if tag == rpc.RPC_TYPE_INT32:
            args.append((tag, struct.unpack("!i", _recv_exact(sock, 4))[0]))
        elif tag == rpc.RPC_TYPE_STRING:
            length = struct.unpack("!i", _recv_exact(sock, 4))[0]
            args.append((tag, _recv_exact(sock, length).decode("utf-8")))
        else:
            raise AssertionError(f"unexpected tag {tag}")


def _send_rpc_string_reply(sock: socket.socket, payload: str) -> None:
    enc = payload.encode("utf-8")
    sock.sendall(
        struct.pack("!3i", rpc.RPC_MESSAGE_REPLY, rpc.RPC_TYPE_STRING, len(enc))
        + enc
        + struct.pack("!2i", rpc.RPC_MESSAGE_END, rpc.RPC_MESSAGE_ACK)
    )


class NativeGesturesOfflineTest(unittest.TestCase):
    def test_guest_probe_portability_audit_and_positive_control(self) -> None:
        src = PROBE_SRC.read_text(encoding="utf-8")
        self.assertEqual(audit_probe_source(src), [])
        self.assertIn("#include <Multiverse.h>", src)
        # Positive control mutant: planted 0xfe67 / inline asm MUST be caught.
        self.assertNotEqual(audit_probe_source(src + "\n/* 0xfe67 */\n"), [])
        self.assertNotEqual(audit_probe_source(src + "\n__asm__(\"nop\");\n"), [])

    def test_cpp_input_gesture_unit_and_mutant_suite(self) -> None:
        with tempfile.TemporaryDirectory(prefix="i228-cpp-") as tdir:
            bin_path = Path(tdir) / "test_input_gesture"
            cmd = [
                "c++", "-std=c++17", "-pthread", "-Wall", "-Wextra", "-Werror",
                str(TEST_INPUT_GESTURE_CPP),
                "-o", str(bin_path),
            ]
            comp = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
            self.assertEqual(comp.returncode, 0, comp.stdout + comp.stderr)
            for mode in ("1", "0"):
                run = subprocess.run([str(bin_path)], capture_output=True, text=True, timeout=30,
                                     env={**os.environ, "NS_USB_HID_16BIT": mode})
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
                self.assertIn("ALL test_input_gesture CHECKS PASSED", run.stdout)

    def test_restart_hands_pointer_mode_back_to_host_capture(self) -> None:
        # The worker injects nothing after a Restart, so these two host paths own the reset.
        rpc_src = RPC_SERVER_CPP.read_text(encoding="utf-8")
        notify = rpc_src[rpc_src.index("void ns_rpc_gesture_notify_restart(void) {"):]
        notify = notify[:notify.index("\n}\n")]
        self.assertIn("ns_rpc_mouse_rel_mode.store(false", notify)
        video_src = VIDEO_SDL3_CPP.read_text(encoding="utf-8")
        reset = video_src[video_src.index("void VideoPlatformResetForRestart(void)\n{"):]
        reset = reset[:reset.index("\n}\n")]
        self.assertIn("sdl3_sync_rel_mode_for_restart(s_sdl3_mouse_grabbed, HostMouseSetRelMode);",
                      reset)

    def test_usb_hid_mouse_unchanged_no_fixed_34ms_hold(self) -> None:
        # Binding #228 design rule: usb_hid_mouse.h must NOT carry a 34 ms button hold.
        text = USB_HID_MOUSE_H.read_text(encoding="utf-8")
        self.assertNotRegex(text, r"34\s*\*\s*1000|34000000|settle_hold|button_hold_ns")

    def test_cross_language_bounds_parity(self) -> None:
        hdr = INPUT_GESTURE_H.read_text(encoding="utf-8")
        rs = MCP_TOOLS_RS.read_text(encoding="utf-8")
        self.assertRegex(hdr, r"#define\s+INPUT_GESTURE_MAX_STEPS\s+128\b")
        self.assertRegex(hdr, r"#define\s+INPUT_GESTURE_MAX_STEP_DWELL_TICKS\s+600\b")
        self.assertRegex(hdr, r"#define\s+INPUT_GESTURE_MAX_TOTAL_DWELL_TICKS\s+1800\b")
        self.assertIn("raw_steps.len() > 128", rs)
        self.assertIn("total_dwell > 1800", rs)
        self.assertEqual(rpc.METHOD_INPUT_GESTURE, 76)
        self.assertEqual(rpc._rpc_schema.RPC_METHOD_TIERS[76], "host_control")

    def test_python_rpc_and_console_wire_roundtrip_and_subdivision(self) -> None:
        steps = console_frame.RpcConsole.build_polyline_gesture_steps(
            ((150, 210), (225, 275), (300, 200), (375, 275), (450, 210)),
            max_segment_px=8,
        )
        self.assertGreater(len(steps), 6)
        self.assertLessEqual(len(steps), 128)
        self.assertEqual((steps[0]["x"], steps[0]["y"], steps[0]["buttons"]), (150, 210, 1))
        self.assertEqual((steps[-1]["x"], steps[-1]["y"], steps[-1]["buttons"]), (450, 210, 0))

        with tempfile.TemporaryDirectory(dir="/tmp", prefix="i228-rpc-") as tdir:
            sock_path = Path(tdir) / "rpc.sock"
            srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            srv.bind(str(sock_path))
            srv.listen(1)
            received: list[dict] = []

            def _serve() -> None:
                conn, _ = srv.accept()
                try:
                    for _ in range(3):
                        method, args = _read_rpc_request(conn)
                        assert method == rpc.METHOD_INPUT_GESTURE
                        assert len(args) == 1 and args[0][0] == rpc.RPC_TYPE_STRING
                        plan = json.loads(str(args[0][1]))
                        received.append(plan)
                        act = plan.get("action", "run")
                        if act == "capabilities":
                            _send_rpc_string_reply(conn, json.dumps({
                                "ok": True, "status": "completed", "reason": "capabilities",
                                "capabilities": {"supported": True, "max_steps": 128},
                            }))
                        elif act == "cancel":
                            _send_rpc_string_reply(conn, json.dumps({
                                "ok": True, "status": "cancelled", "reason": "cancel_requested",
                            }))
                        else:
                            _send_rpc_string_reply(conn, json.dumps({
                                "ok": True, "status": "completed", "reason": "ok",
                                "steps_requested": len(plan["steps"]),
                                "steps_completed": len(plan["steps"]),
                                "release_confirmed": True,
                                "unconfirmed_release": False,
                            }))
                finally:
                    conn.close()
                    srv.close()

            th = threading.Thread(target=_serve, daemon=True)
            th.start()
            with rpc.RpcClient.connect(sock_path, timeout=5.0) as client:
                cap = client.input_gesture({"action": "capabilities"})
                self.assertTrue(cap["capabilities"]["supported"])
                run_rep = client.input_gesture({"action": "run", "steps": steps})
                self.assertTrue(run_rep["ok"])
                self.assertEqual(run_rep["steps_completed"], len(steps))
                can_rep = client.input_gesture({"action": "cancel"})
                self.assertEqual(can_rep["status"], "cancelled")
            th.join(timeout=5.0)
            self.assertEqual(len(received), 3)

    def test_rpc_server_monotonic_cancel_seq_and_mbstate_bit7(self) -> None:
        # Regression guard for PR #269 audit: cancel state must be a monotonic
        # atomic uint64_t sequence (never a mutable bool cleared on finish/start),
        # and MBState ($0172) must test bit 7 (0x80u) per Inside Macintosh.
        rpc_src = RPC_SERVER_CPP.read_text(encoding="utf-8")
        hdr = INPUT_GESTURE_H.read_text(encoding="utf-8")
        self.assertNotIn("ns_gesture_cancel_requested", rpc_src)
        self.assertIn("std::atomic<uint64_t> ns_gesture_cancel_seq{0};", rpc_src)
        self.assertNotRegex(rpc_src, r"ns_gesture_cancel_seq\.store\(")
        self.assertGreaterEqual(
            len(re.findall(r"ns_gesture_cancel_seq\.fetch_add\(1\b", rpc_src)),
            3,
            "expected fetch_add(1) in action:cancel, notify_restart, and exit_server",
        )
        self.assertIn("obs.cancel_seq != start_cancel_seq", hdr)
        self.assertIn("(((mb_word >> 8) & 0x80u) == 0u)", rpc_src)

    def test_journal_scorer_rejects_distorted_path_with_same_endpoint(self) -> None:
        sample = "\n".join([
            "INIT probe=GuestGestureProbe os=0x0922 direct_pointer_ext=0 applebridge_ext=0 guest_agent_ext=0",
            "STROKE seq=1 sha256=aaaa px=340 samples=40 start_x=150 start_y=210 end_x=450 end_y=210 c0=0 c1=0 c2=0 c3=0 c4=0 ordered3=5 ordered1=5 max_dev_d10=5 ticks=45 final_btn=0",
            "STROKE seq=2 sha256=aaaa px=340 samples=40 start_x=150 start_y=210 end_x=450 end_y=210 c0=0 c1=0 c2=0 c3=0 c4=0 ordered3=5 ordered1=5 max_dev_d10=5 ticks=46 final_btn=0",
            "STROKE seq=3 sha256=bbbb px=301 samples=20 start_x=150 start_y=210 end_x=450 end_y=210 c0=0 c1=65 c2=10 c3=65 c4=0 ordered3=1 ordered1=1 max_dev_d10=473 ticks=30 final_btn=0",
        ])
        parsed = parse_gesture_journal(sample)
        good_sum = _summarize_strokes(parsed["strokes"][:2])
        self.assertEqual(good_sum["reference_sha256"], "aaaa")
        self.assertEqual(good_sum["reference_sha256_matches"], 2)
        self.assertEqual(good_sum["exact_all5_corners"], 2)
        distorted = parsed["strokes"][2]
        self.assertEqual((distorted["end_x"], distorted["end_y"]), ("450", "210"))
        self.assertNotEqual(distorted["sha256"], good_sum["reference_sha256"])
        self.assertLess(int(distorted["ordered3"]), 5)


if __name__ == "__main__":
    unittest.main()
