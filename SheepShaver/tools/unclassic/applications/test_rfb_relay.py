"""Unit and integration tests for rfb_relay.py (RFB 003.008 terminator + uc3/uc.mux)."""

import socket
import struct
import threading
import time
import unittest

import numpy as np

import rfb_relay as rr
from tracking import MenuClock


def _recv_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError("unexpected EOF")
        buf.extend(chunk)
    return bytes(buf)


def _recv_host_msg(sock: socket.socket) -> tuple[int, int, bytes]:
    hdr = _recv_exact(sock, rr.UC3_HOST_HDR_LEN)
    msg_type, flags, length = struct.unpack(">HHI", hdr)
    payload = _recv_exact(sock, length) if length else b""
    return msg_type, flags, payload


def _recv_mux_frame(sock: socket.socket) -> tuple[int, int, int, bytes]:
    hdr = _recv_exact(sock, rr.UC3_MUX_HDR_LEN)
    ch, epoch, flags, length = struct.unpack(">HIHI", hdr)
    payload = _recv_exact(sock, length) if length else b""
    return ch, epoch, flags, payload


def _make_server_init(w: int, h: int, name: bytes = b"WayVNC") -> bytes:
    pf = struct.pack(">BBBBHHHBBBBBB", 32, 24, 0, 1, 255, 255, 255, 16, 8, 0, 0, 0, 0)
    return struct.pack(">HH", w, h) + pf + struct.pack(">I", len(name)) + name


def _parse_rfb_client_msgs(data: bytes) -> list[tuple]:
    out = []
    pos = 0
    while pos < len(data):
        t = data[pos]
        if t == rr.RFB_C2S_SET_PIXEL_FORMAT:
            out.append(("SetPixelFormat", data[pos : pos + 20]))
            pos += 20
        elif t == rr.RFB_C2S_SET_ENCODINGS:
            count = struct.unpack_from(">H", data, pos + 2)[0]
            encs = struct.unpack_from(f">{count}i", data, pos + 4)
            out.append(("SetEncodings", encs))
            pos += 4 + 4 * count
        elif t == rr.RFB_C2S_FB_UPDATE_REQ:
            inc, x, y, w, h = struct.unpack_from(">BHHHH", data, pos + 1)
            out.append(("FramebufferUpdateRequest", inc, x, y, w, h))
            pos += 10
        elif t == rr.RFB_C2S_KEY_EVENT:
            down, ks = struct.unpack_from(">BxxI", data, pos + 1)
            out.append(("KeyEvent", bool(down), ks))
            pos += 8
        elif t == rr.RFB_C2S_POINTER_EVENT:
            btns, x, y = struct.unpack_from(">BHH", data, pos + 1)
            out.append(("PointerEvent", btns, x, y))
            pos += 6
        elif t == rr.RFB_C2S_CLIENT_CUT_TEXT:
            length = struct.unpack_from(">I", data, pos + 4)[0]
            out.append(("ClientCutText", data[pos + 8 : pos + 8 + length]))
            pos += 8 + length
        elif t == rr.RFB_C2S_SET_DESKTOP_SIZE:
            w, h, n = struct.unpack_from(">HHBx", data, pos + 2)
            screens = []
            off = pos + 8
            for _ in range(n):
                screens.append(struct.unpack_from(">IHHHHI", data, off))
                off += 16
            out.append(("SetDesktopSize", w, h, screens))
            pos = off
        else:
            raise AssertionError(f"unknown C2S RFB msg {t} at {pos}")
    return out


class RfbSessionUnitTests(unittest.TestCase):
    def _setup_session(self, w=64, h=64, depth=32):
        mux_out = bytearray()
        uc3_out = []

        def send_mux(ch, epoch, flags, payload=b""):
            if flags & rr.UC3_MUX_DATA:
                mux_out.extend(payload)

        def send_uc3(pkt):
            msg_type, flags, length = struct.unpack_from(">HHI", pkt, 0)
            uc3_out.append((msg_type, flags, pkt[8 : 8 + length]))

        sess = rr.RfbSession(
            channel_id=1,
            epoch=1,
            session_id=1,
            generation=1,
            app_id="geany",
            width=w,
            height=h,
            pixel_depth=depth,
            send_mux=send_mux,
            send_uc3=send_uc3,
        )
        sess.on_mux_ready()
        # Complete RFB 3.8 handshake
        sess.on_mux_data(b"RFB 003.008\n")
        self.assertEqual(bytes(mux_out), b"RFB 003.008\n")
        mux_out.clear()

        sess.on_mux_data(b"\x01\x01")  # 1 security type: None (1)
        self.assertEqual(bytes(mux_out), b"\x01")
        mux_out.clear()

        sess.on_mux_data(b"\x00\x00\x00\x00")  # SecurityResult OK
        self.assertEqual(bytes(mux_out), b"\x01")  # ClientInit shared=1
        mux_out.clear()

        sess.on_mux_data(_make_server_init(w, h))
        msgs = _parse_rfb_client_msgs(bytes(mux_out))
        mux_out.clear()
        self.assertEqual(msgs[0][0], "SetPixelFormat")
        self.assertEqual(msgs[1][0], "SetEncodings")
        self.assertIn(rr.RFB_ENC_EXTENDED_DESKTOP_SIZE, msgs[1][1])
        self.assertEqual(msgs[2], ("FramebufferUpdateRequest", 0, 0, 0, w, h))
        sess.on_uc3_message(rr.UC3H_FOCUS, 0, b"\x01")
        return sess, mux_out, uc3_out

    def test_pixel_normalization_32bpp_and_16bpp(self):
        # XRGB8888 LE bytes: B=0x11, G=0x22, R=0x33, X=0x00
        patch = np.array([[[0x11, 0x22, 0x33, 0x00]]], dtype=np.uint8)
        self.assertEqual(rr.normalize_pixels(patch, 32), b"\xFF\x33\x22\x11")
        # RGB555 BE: R5=(0x33>>3)=6, G5=(0x22>>3)=4, B5=(0x11>>3)=2 -> (6<<10)|(4<<5)|2 = 0x1882
        self.assertEqual(rr.normalize_pixels(patch, 16), struct.pack(">H", (6 << 10) | (4 << 5) | 2))

    def test_dirty_rect_coalescing_credit_and_pause(self):
        sess, mux_out, uc3_out = self._setup_session(64, 64, 32)
        # First full Raw update
        raw_full = bytes([0x10, 0x20, 0x30, 0x00]) * (64 * 64)
        update1 = (
            struct.pack(">BBH", rr.RFB_S2C_FB_UPDATE, 0, 1)
            + struct.pack(">HHHHi", 0, 0, 64, 64, rr.RFB_ENC_RAW)
            + raw_full
        )
        # Split across two chunks to test partial buffering
        sess.on_mux_data(update1[:50])
        self.assertEqual(len(uc3_out), 0)
        sess.on_mux_data(update1[50:])
        self.assertEqual(len(uc3_out), 1)
        msg_type, _, payload = uc3_out.pop(0)
        self.assertEqual(msg_type, rr.UC3H_FRAME)
        rev, fbw, fbh, fflags, rcount = struct.unpack_from(">IHHHH", payload, 0)
        self.assertEqual((rev, fbw, fbh, fflags, rcount), (1, 64, 64, rr.UC3H_FRAME_FULL, 1))

        # Now credit is held (rev 1 not yet presented). Send two updates:
        # they must coalesce and NOT emit UC3H_FRAME until UC3H_PRESENT(1).
        rect_a = bytes([0x01, 0x02, 0x03, 0x00]) * (4 * 4)
        rect_b = bytes([0x04, 0x05, 0x06, 0x00]) * (4 * 4)
        upd_a = (
            struct.pack(">BBH", 0, 0, 1)
            + struct.pack(">HHHHi", 2, 2, 4, 4, rr.RFB_ENC_RAW)
            + rect_a
        )
        upd_b = (
            struct.pack(">BBH", 0, 0, 1)
            + struct.pack(">HHHHi", 10, 10, 4, 4, rr.RFB_ENC_RAW)
            + rect_b
        )
        sess.on_mux_data(upd_a)
        self.assertEqual(len(uc3_out), 0)
        # Pause BEFORE upd_b arrives -> upd_b answers the in-flight request while paused,
        # coalesces with upd_a, emits ZERO UC3H_FRAMEs, and sends ZERO new FramebufferUpdateRequests!
        sess.on_uc3_message(rr.UC3H_PAUSE, 0, b"\x01")
        mux_out.clear()
        sess.on_mux_data(upd_b)
        self.assertEqual(len(uc3_out), 0)
        self.assertEqual(len(mux_out), 0)

        # Present(1) while still paused -> still holds frame and sends no RFB request
        sess.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", 1))
        self.assertEqual(len(uc3_out), 0)
        self.assertEqual(len(mux_out), 0)

        # Unpause -> emits coalesced frame rev 2 with 2 dirty rects + sends FramebufferUpdateRequest
        sess.on_uc3_message(rr.UC3H_PAUSE, 0, b"\x00")
        self.assertEqual(len(uc3_out), 1)
        msg_type, _, payload = uc3_out.pop(0)
        self.assertEqual(msg_type, rr.UC3H_FRAME)
        rev, _, _, fflags, rcount = struct.unpack_from(">IHHHH", payload, 0)
        self.assertEqual((rev, fflags, rcount), (2, 0, 2))
        msgs = _parse_rfb_client_msgs(bytes(mux_out))
        self.assertEqual(msgs[-1][0], "FramebufferUpdateRequest")

    def test_extended_desktop_size_and_resize(self):
        sess, mux_out, uc3_out = self._setup_session(64, 64, 32)
        ext_payload = struct.pack(">Bxxx", 1) + struct.pack(">IHHHHI", 0xCAFEBABE, 0, 0, 80, 72, 0x00000007)
        upd = (
            struct.pack(">BBH", 0, 0, 1)
            + struct.pack(">HHHHi", 0, 0, 80, 72, rr.RFB_ENC_EXTENDED_DESKTOP_SIZE)
            + ext_payload
        )
        sess.on_mux_data(upd)
        self.assertTrue(any(m[0] == rr.UC3H_RESIZED for m in uc3_out))
        mux_out.clear()
        sess.on_uc3_message(rr.UC3H_RESIZE, 0, struct.pack(">HHBB", 120, 96, 16, 0))
        msgs = _parse_rfb_client_msgs(bytes(mux_out))
        self.assertEqual(
            msgs[-1],
            ("SetDesktopSize", 120, 96, [(0xCAFEBABE, 0, 0, 120, 96, 0x00000007)]),
        )

    def test_clipboard_quarantine(self):
        sess, mux_out, uc3_out = self._setup_session(64, 64, 32)
        # Unsolicited ServerCutText must be dropped
        cut = struct.pack(">BxxxI", rr.RFB_S2C_SERVER_CUT_TEXT, 6) + b"secret"
        sess.on_mux_data(cut)
        self.assertEqual(len(uc3_out), 0)
        self.assertEqual(sess.dropped_server_cut_count, 1)

        # Arm Copy -> ServerCutText emitted once, second one dropped
        sess.on_uc3_message(rr.UC3H_CLIP_ARM_COPY, 0, b"")
        sess.on_mux_data(cut)
        self.assertEqual(len(uc3_out), 1)
        self.assertEqual(uc3_out[0][0], rr.UC3H_CLIP_DATA)
        self.assertEqual(uc3_out[0][2], b"secret")
        uc3_out.clear()
        sess.on_mux_data(cut)
        self.assertEqual(len(uc3_out), 0)

        # Explicit Paste -> ClientCutText
        mux_out.clear()
        sess.on_uc3_message(rr.UC3H_CLIP_PUT, 0, b"hello")
        self.assertEqual(_parse_rfb_client_msgs(bytes(mux_out)), [("ClientCutText", b"hello")])

    def test_adb_keysym_and_release_all(self):
        sess, mux_out, _ = self._setup_session(64, 64, 32)
        # Option + 'a' with MacRoman Option-mutated char 0x8C -> Alt_L down + 'a' (0x61), NOT 0x8C!
        pkt = struct.pack(">BBBBHBB", rr.UC3_INPUT_KEY_DOWN, 0, 0x00, 0, rr.UC3_MOD_OPTION, 0x8C, 0)
        sess.on_uc3_message(rr.UC3H_INPUT, 0, pkt)
        msgs = _parse_rfb_client_msgs(bytes(mux_out))
        self.assertEqual(msgs, [("KeyEvent", True, rr.XK_ALT_L), ("KeyEvent", True, ord("a"))])
        mux_out.clear()

        # Cmd + Shift + '1' -> Control_L + Shift_L + '!'
        pkt2 = struct.pack(
            ">BBBBHBB", rr.UC3_INPUT_KEY_DOWN, 0, 0x12, 0, rr.UC3_MOD_CMD | rr.UC3_MOD_SHIFT, ord("!"), 0
        )
        sess.on_uc3_message(rr.UC3H_INPUT, 0, pkt2)
        msgs2 = _parse_rfb_client_msgs(bytes(mux_out))
        self.assertIn(("KeyEvent", True, rr.XK_CONTROL_L), msgs2)
        self.assertIn(("KeyEvent", True, rr.XK_SHIFT_L), msgs2)
        self.assertIn(("KeyEvent", False, rr.XK_ALT_L), msgs2)
        self.assertIn(("KeyEvent", True, ord("!")), msgs2)
        mux_out.clear()

        # Right mouse button press -> RFB bit 2 (4)
        ptr = struct.pack(">BBHHBB", rr.UC3_INPUT_POINTER_BUTTON, 0, 10, 20, rr.UC3_BTN_RIGHT, 0)
        sess.on_uc3_message(rr.UC3H_INPUT, 0, ptr)
        self.assertEqual(_parse_rfb_client_msgs(bytes(mux_out)), [("PointerEvent", 4, 10, 20)])
        mux_out.clear()

        # UC3H_FOCUS(0) releases held keys, modifiers, and pointer buttons
        sess.on_uc3_message(rr.UC3H_FOCUS, 0, b"\x00")
        msgs3 = _parse_rfb_client_msgs(bytes(mux_out))
        self.assertIn(("KeyEvent", False, ord("a")), msgs3)
        self.assertIn(("KeyEvent", False, ord("!")), msgs3)
        self.assertIn(("KeyEvent", False, rr.XK_CONTROL_L), msgs3)
        self.assertIn(("KeyEvent", False, rr.XK_SHIFT_L), msgs3)
        self.assertIn(("PointerEvent", 0, 10, 20), msgs3)

    def test_handshake_bounds_and_colourmap_framing(self):
        # Data before UC3_MUX_READY fails closed.
        sess0 = rr.RfbSession(1, 1, 1, 1, "geany", 64, 64, 32, lambda *_: None, lambda *_: None)
        with self.assertRaises(ValueError):
            sess0.on_mux_data(b"RFB 003.008\n")

        # Non-3.8 banner rejected.
        sess0.on_mux_ready()
        with self.assertRaises(ValueError):
            sess0.on_mux_data(b"RFB 003.007\n")

        # Oversized security failure reason fails immediately instead of stalling.
        sess1 = rr.RfbSession(1, 1, 1, 1, "geany", 64, 64, 32, lambda *_: None, lambda *_: None)
        sess1.on_mux_ready()
        sess1.on_mux_data(b"RFB 003.008\n")
        with self.assertRaises(ValueError):
            sess1.on_mux_data(b"\x00" + struct.pack(">I", 999999) + b"x" * 37)

        # SetColourMapEntries decodes full 6-byte header (>BBHH) across fragmented chunks,
        # leaving Bell and subsequent Raw update cleanly aligned.
        sess, _, uc3_out = self._setup_session(64, 64, 32)
        cmap = struct.pack(">BBHH", rr.RFB_S2C_SET_CMAP, 0, 0, 1) + struct.pack(">HHH", 1, 2, 3)
        bell = bytes([rr.RFB_S2C_BELL])
        raw = (
            struct.pack(">BBH", rr.RFB_S2C_FB_UPDATE, 0, 1)
            + struct.pack(">HHHHi", 0, 0, 2, 2, rr.RFB_ENC_RAW)
            + b"\x01\x02\x03\x00" * 4
        )
        blob = cmap + bell + raw
        for i in range(len(blob)):
            sess.on_mux_data(blob[i : i + 1])
        self.assertEqual(len(uc3_out), 1)
        self.assertEqual(uc3_out[0][0], rr.UC3H_FRAME)

    def test_focus_clipboard_gate_utf8_and_key_repeat(self):
        sess, mux_out, uc3_out = self._setup_session(64, 64, 32)
        # Unfocused session must reject ARM_COPY, ServerCutText, PUT, and key input.
        sess.on_uc3_message(rr.UC3H_FOCUS, 0, b"\x00")
        mux_out.clear()
        sess.on_uc3_message(rr.UC3H_CLIP_ARM_COPY, 0, b"")
        sess.on_mux_data(struct.pack(">BxxxI", rr.RFB_S2C_SERVER_CUT_TEXT, 4) + b"leak")
        self.assertEqual(len(uc3_out), 0)
        sess.on_uc3_message(rr.UC3H_CLIP_PUT, 0, b"nope")
        sess.on_uc3_message(
            rr.UC3H_INPUT, 0, struct.pack(">BBBBHBB", rr.UC3_INPUT_KEY_DOWN, 0, 0x00, 0, 0, ord("a"), 0)
        )
        self.assertEqual(len(mux_out), 0)

        # Focused key repeat preserves original keysym even if Shift lifts mid-repeat.
        sess.on_uc3_message(rr.UC3H_FOCUS, 0, b"\x01")
        sess.on_uc3_message(
            rr.UC3H_INPUT, 0, struct.pack(">BBBBHBB", rr.UC3_INPUT_KEY_DOWN, 0, 0x00, 0, rr.UC3_MOD_SHIFT, ord("A"), 0)
        )
        sess.on_uc3_message(
            rr.UC3H_INPUT, 0, struct.pack(">BBBBHBB", rr.UC3_INPUT_KEY_DOWN, 0, 0x00, 0, 0, ord("a"), 0)
        )
        sess.on_uc3_message(
            rr.UC3H_INPUT, 0, struct.pack(">BBBBHBB", rr.UC3_INPUT_KEY_UP, 0, 0x00, 0, 0, ord("a"), 0)
        )
        msgs = _parse_rfb_client_msgs(bytes(mux_out))
        key_ups = [m for m in msgs if m[0] == "KeyEvent" and not m[1] and m[2] in (ord("A"), ord("a"))]
        self.assertEqual(key_ups, [("KeyEvent", False, ord("A"))])

        # UTF-8 truncation preserves codepoint boundary.
        emoji_bytes = ("\U0001F600" * 20000).encode("utf-8")
        trimmed = rr._truncate_utf8(emoji_bytes, rr.UC3_CLIP_MAX_BYTES)
        self.assertLessEqual(len(trimmed), rr.UC3_CLIP_MAX_BYTES)
        trimmed.decode("utf-8")

    def test_resize_state_machine_refusal_depth_and_refresh(self):
        sess, mux_out, uc3_out = self._setup_session(64, 64, 32)
        # Resize before ExtendedDesktopSize screen IDs arrive queues without inventing screen 0.
        sess.on_uc3_message(rr.UC3H_RESIZE, 1, struct.pack(">HHBB", 100, 80, 32, 0))
        self.assertEqual(_parse_rfb_client_msgs(bytes(mux_out)), [])

        # Server advertises screen ID 0x12345678 at 64x64 -> queued resize fires immediately!
        ext0 = struct.pack(">Bxxx", 1) + struct.pack(">IHHHHI", 0x12345678, 0, 0, 64, 64, 0)
        sess.on_mux_data(
            struct.pack(">BBH", 0, 0, 1)
            + struct.pack(">HHHHi", 0, 0, 64, 64, rr.RFB_ENC_EXTENDED_DESKTOP_SIZE)
            + ext0
        )
        msgs = _parse_rfb_client_msgs(bytes(mux_out))
        self.assertEqual(
            msgs[-2],
            ("SetDesktopSize", 100, 80, [(0x12345678, 0, 0, 100, 80, 0)]),
        )
        mux_out.clear()

        # Server accepts client resize (x=1, y=0) and sends raw pixels -> UC3H_FRAME carries resize_seq=1.
        ext1 = struct.pack(">Bxxx", 1) + struct.pack(">IHHHHI", 0x12345678, 0, 0, 100, 80, 0)
        raw = b"\x11\x22\x33\x00" * (100 * 80)
        sess.on_mux_data(
            struct.pack(">BBH", 0, 0, 2)
            + struct.pack(">HHHHi", 1, 0, 100, 80, rr.RFB_ENC_EXTENDED_DESKTOP_SIZE)
            + ext1
            + struct.pack(">HHHHi", 0, 0, 100, 80, rr.RFB_ENC_RAW)
            + raw
        )
        frames = [m for m in uc3_out if m[0] == rr.UC3H_FRAME]
        self.assertEqual(len(frames), 1)
        self.assertEqual(frames[0][1], 1)  # flags == resize_seq == 1
        uc3_out.clear()

        # Server refuses resize (x=1, y=2) -> reconciles back to 100x80 via UC3H_RESIZED.
        sess.on_uc3_message(rr.UC3H_RESIZE, 2, struct.pack(">HHBB", 200, 160, 32, 0))
        ext_refuse = struct.pack(">Bxxx", 1) + struct.pack(">IHHHHI", 0x12345678, 0, 0, 100, 80, 0)
        sess.on_mux_data(
            struct.pack(">BBH", 0, 0, 1)
            + struct.pack(">HHHHi", 1, 2, 100, 80, rr.RFB_ENC_EXTENDED_DESKTOP_SIZE)
            + ext_refuse
        )
        self.assertTrue(any(m[0] == rr.UC3H_RESIZED and struct.unpack(">HHH", m[2])[:2] == (100, 80) for m in uc3_out))

        # Stale UC3H_PRESENT_DROPPED (rev != pending_credit_rev) must be ignored; matching rev releases credit.
        rev_before = sess.pending_credit_rev
        self.assertIsNotNone(rev_before)
        sess.on_uc3_message(rr.UC3H_PRESENT, rr.UC3H_PRESENT_DROPPED, struct.pack(">I", rev_before + 100))
        self.assertEqual(sess.pending_credit_rev, rev_before)
        uc3_out.clear()
        sess.on_uc3_message(rr.UC3H_PRESENT, rr.UC3H_PRESENT_DROPPED, struct.pack(">I", rev_before))
        self.assertNotEqual(sess.pending_credit_rev, rev_before)
        self.assertTrue(any(m[0] == rr.UC3H_FRAME for m in uc3_out))
        if sess.pending_credit_rev is not None:
            sess.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", sess.pending_credit_rev))
        uc3_out.clear()
        sess.on_uc3_message(rr.UC3H_RESIZE, 3, struct.pack(">HHBB", 100, 80, 16, 0))
        self.assertTrue(any(m[0] == rr.UC3H_FRAME and m[1] == 3 for m in uc3_out))
        uc3_out.clear()
        sess.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", sess.pending_credit_rev))
        uc3_out.clear()
        sess.on_uc3_message(rr.UC3H_REFRESH, 0, b"")
        self.assertTrue(any(m[0] == rr.UC3H_FRAME for m in uc3_out))

    def test_atomic_fbu_exact_and_pause_dropped_credit(self):
        sess, mux_out, uc3_out = self._setup_session(64, 64, 32)
        # Deliver initial 64x64 pixel update -> pending_credit_rev == 1.
        init_raw = b"\x01\x02\x03\x00" * (64 * 64)
        sess.on_mux_data(
            struct.pack(">BBH", 0, 0, 1)
            + struct.pack(">HHHHi", 0, 0, 64, 64, rr.RFB_ENC_RAW)
            + init_raw
        )
        rev1 = sess.pending_credit_rev
        self.assertIsNotNone(rev1)
        # Send header + CopyRect + incomplete Raw rect -> incomplete FBU
        rect2_raw = b"\x55\x66\x77\x00" * 16
        fbu = (
            struct.pack(">BBH", 0, 0, 2)
            + struct.pack(">HHHHi", 0, 0, 4, 4, rr.RFB_ENC_COPYRECT)
            + struct.pack(">HH", 8, 8)
            + struct.pack(">HHHHi", 10, 10, 4, 4, rr.RFB_ENC_RAW)
            + rect2_raw
        )
        sess.on_mux_data(fbu[:-8])
        self.assertIsNotNone(sess._fbu_remaining)
        uc3_out.clear()
        sess.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", rev1))
        sess.on_uc3_message(rr.UC3H_REFRESH, 0, b"")
        self.assertEqual([m for m in uc3_out if m[0] == rr.UC3H_FRAME], [])
        sess.on_mux_data(fbu[-8:])
        frames = [m for m in uc3_out if m[0] == rr.UC3H_FRAME]
        self.assertEqual(len(frames), 1)
        rev2 = sess.pending_credit_rev

        # Pause -> UC3H_PRESENT_DROPPED(rev2) -> Resume -> publishes without stalled credit!
        uc3_out.clear()
        sess.on_uc3_message(rr.UC3H_PAUSE, 0, b"\x01")
        sess.on_uc3_message(rr.UC3H_PRESENT, rr.UC3H_PRESENT_DROPPED, struct.pack(">I", rev2))
        self.assertEqual([m for m in uc3_out if m[0] == rr.UC3H_FRAME], [])
        sess.on_uc3_message(rr.UC3H_PAUSE, 0, b"\x00")
        self.assertTrue(any(m[0] == rr.UC3H_FRAME for m in uc3_out))

        # Clip ARM_COPY echoes nonzero req_id in UC3H_CLIP_DATA flags.
        uc3_out.clear()
        sess.on_uc3_message(rr.UC3H_FOCUS, 0, b"\x01")
        sess.on_uc3_message(rr.UC3H_CLIP_ARM_COPY, 42, b"")
        sess.on_mux_data(struct.pack(">BBHI", 3, 0, 0, 5) + b"alpha")
        self.assertEqual(uc3_out, [(rr.UC3H_CLIP_DATA, 42, b"alpha")])

    def test_resize_fast_reversal_no_screen_timeout_and_no_late_rollback(self):
        # 1) Fast reversal 64x64 -> 80x72 -> 64x64 before screens arrive cancels SetDesktopSize.
        sess, mux_out, uc3_out = self._setup_session(64, 64, 32)
        sess.on_uc3_message(rr.UC3H_RESIZE, 1, struct.pack(">HHBB", 80, 72, 32, 0))
        sess.on_uc3_message(rr.UC3H_RESIZE, 2, struct.pack(">HHBB", 64, 64, 32, 0))
        ext0 = struct.pack(">Bxxx", 1) + struct.pack(">IHHHHI", 0x1111, 0, 0, 64, 64, 0)
        sess.on_mux_data(
            struct.pack(">BBH", 0, 0, 1)
            + struct.pack(">HHHHi", 0, 0, 64, 64, rr.RFB_ENC_EXTENDED_DESKTOP_SIZE)
            + ext0
        )
        self.assertFalse(any(m[0] == "SetDesktopSize" for m in _parse_rfb_client_msgs(bytes(mux_out))))

        # 2) Pending resize without initial screen IDs times out cleanly!
        sess2, _m2, u2 = self._setup_session(64, 64, 32)
        sess2.on_uc3_message(rr.UC3H_RESIZE, 1, struct.pack(">HHBB", 96, 80, 32, 0))
        u2.clear()
        sess2.check_timeouts(sess2.pending_resize_deadline + 0.1)
        self.assertTrue(any(m[0] == rr.UC3H_RESIZED and struct.unpack(">HHH", m[2])[:2] == (64, 64) for m in u2))

        # 3) Late ExtendedDesktopSize reply for older seq does not roll back newer desired size.
        mux_out.clear()
        sess.on_uc3_message(rr.UC3H_RESIZE, 3, struct.pack(">HHBB", 96, 80, 32, 0))
        sess.on_uc3_message(rr.UC3H_RESIZE, 4, struct.pack(">HHBB", 128, 96, 32, 0))
        u_before = len(uc3_out)
        ext_old = struct.pack(">Bxxx", 1) + struct.pack(">IHHHHI", 0x1111, 0, 0, 96, 80, 0)
        sess.on_mux_data(
            struct.pack(">BBH", 0, 0, 1)
            + struct.pack(">HHHHi", 1, 0, 96, 80, rr.RFB_ENC_EXTENDED_DESKTOP_SIZE)
            + ext_old
        )
        # Must NOT emit UC3H_RESIZED back to 96x80, and MUST immediately send 128x96!
        self.assertFalse(any(m[0] == rr.UC3H_RESIZED for m in uc3_out[u_before:]))
        self.assertEqual((sess.width, sess.height), (128, 96))
        self.assertIn(
            ("SetDesktopSize", 128, 96),
            [m[:3] for m in _parse_rfb_client_msgs(bytes(mux_out))],
        )


class MuxRelayIntegrationTests(unittest.TestCase):
    def test_concurrent_apps_crash_isolation_and_unapproved_rejection(self):
        host_mux, linux_mux = socket.socketpair()
        ln = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        sock_path = f"/tmp/uc3-test-{id(self)}.sock"
        self.addCleanup(lambda: ln.close())
        self.addCleanup(host_mux.close)
        self.addCleanup(linux_mux.close)
        import os

        if os.path.exists(sock_path):
            os.unlink(sock_path)
        ln.bind(sock_path)
        ln.listen(8)
        self.addCleanup(lambda: os.path.exists(sock_path) and os.unlink(sock_path))

        relay = rr.MuxRelay(host_mux, [ln])
        linux_mux.sendall(
            rr.pack_mux_frame(0, 0, rr.UC3_MUX_HELLO, b"0 123 11111111-2222-3333-4444-555555555555")
        )
        info = relay.wait_hello(timeout=2)
        self.assertEqual(info[1], 123)

        stop = threading.Event()
        t = threading.Thread(target=relay.serve, args=(stop,))
        t.start()
        self.addCleanup(lambda: (stop.set(), t.join(timeout=2)))

        # Unapproved app_id must fail closed and never emit UC3_MUX_OPEN
        bad = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.addCleanup(bad.close)
        bad.connect(sock_path)
        bad_open = struct.pack(">IIHHBB", 1, 1, 512, 384, 32, 4) + b"bash"
        bad.sendall(rr.pack_host_msg(rr.UC3H_OPEN, bad_open))
        mtype, _, _ = _recv_host_msg(bad)
        self.assertEqual(mtype, rr.UC3H_CLOSED)

        # Open Firefox and Geany concurrently
        c1 = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        c2 = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.addCleanup(c1.close)
        self.addCleanup(c2.close)
        c1.connect(sock_path)
        c2.connect(sock_path)
        c1.sendall(rr.pack_host_msg(rr.UC3H_OPEN, struct.pack(">IIHHBB", 1, 1, 64, 64, 32, 7) + b"firefox"))
        ch1, ep1, fl1, p1 = _recv_mux_frame(linux_mux)
        self.assertEqual((ch1, ep1, fl1, p1), (1, 1, rr.UC3_MUX_OPEN, b"firefox\x0064x64"))

        c2.sendall(rr.pack_host_msg(rr.UC3H_OPEN, struct.pack(">IIHHBB", 2, 1, 64, 64, 32, 5) + b"geany"))
        ch2, ep2, fl2, p2 = _recv_mux_frame(linux_mux)
        self.assertEqual((ch2, ep2, fl2, p2), (2, 2, rr.UC3_MUX_OPEN, b"geany\x0064x64"))

        # Crash ch1 mid-stream + inject stale pre-epoch bytes after RESET_ACK
        linux_mux.sendall(rr.pack_mux_frame(ch1, ep1, rr.UC3_MUX_READY, b"999"))
        linux_mux.sendall(rr.pack_mux_frame(ch1, ep1, rr.UC3_MUX_CLOSE))
        linux_mux.sendall(rr.pack_mux_frame(ch1, ep1, rr.UC3_MUX_RESET_ACK))
        linux_mux.sendall(rr.pack_mux_frame(ch1, ep1, rr.UC3_MUX_DATA, b"GARBAGE"))
        self.assertEqual(_recv_host_msg(c1)[0], rr.UC3H_CLOSED)

        # Re-open ch1 with epoch=3 while ch2 stays alive
        c1b = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.addCleanup(c1b.close)
        c1b.connect(sock_path)
        c1b.sendall(rr.pack_host_msg(rr.UC3H_OPEN, struct.pack(">IIHHBB", 3, 1, 64, 64, 32, 7) + b"firefox"))
        ch1b, ep1b, fl1b, _ = _recv_mux_frame(linux_mux)
        self.assertEqual((ch1b, ep1b, fl1b), (1, 3, rr.UC3_MUX_OPEN))

        # Verify ch2 still works cleanly
        linux_mux.sendall(rr.pack_mux_frame(ch2, ep2, rr.UC3_MUX_READY, b"1000"))
        linux_mux.sendall(rr.pack_mux_frame(ch2, ep2, rr.UC3_MUX_DATA, b"RFB 003.008\n"))
        r_ch, r_ep, r_fl, r_pay = _recv_mux_frame(linux_mux)
        self.assertEqual((r_ch, r_ep, r_fl, r_pay), (2, 2, rr.UC3_MUX_DATA, b"RFB 003.008\n"))

        # Quarantined RESET_ACK retires c1b cleanly and prevents ch=1 reuse (allocates ch=3).
        linux_mux.sendall(
            rr.pack_mux_frame(1, 3, rr.UC3_MUX_ERROR | rr.UC3_MUX_RESET_ACK | rr.UC3_MUX_QUARANTINED, b"boom")
        )
        mtype, _, pay = _recv_host_msg(c1b)
        self.assertEqual((mtype, struct.unpack(">I", pay)[0]), (rr.UC3H_CLOSED, 1))
        c1c = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.addCleanup(c1c.close)
        c1c.connect(sock_path)
        c1c.sendall(rr.pack_host_msg(rr.UC3H_OPEN, struct.pack(">IIHHBB", 4, 1, 64, 64, 32, 7) + b"firefox"))
        self.assertEqual(_recv_mux_frame(linux_mux)[:3], (3, 4, rr.UC3_MUX_OPEN))

        # Legal max 64 KiB CLIP_PUT + coalesced Focus + Pause must pass residual in_buf cleanly.
        big_clip = b"A" * rr.UC3_CLIP_MAX_BYTES
        c2.sendall(
            rr.pack_host_msg(rr.UC3H_FOCUS, b"\x01")
            + rr.pack_host_msg(rr.UC3H_CLIP_PUT, big_clip)
            + rr.pack_host_msg(rr.UC3H_PAUSE, b"\x01")
        )
        deadline = time.monotonic() + 2.0
        while not relay.active_channels[2].rfb.paused and time.monotonic() < deadline:
            time.sleep(0.01)
        self.assertTrue(relay.active_channels[2].rfb.paused)

        # Pre-Open non-OPEN or oversized message fails immediately without waiting for payload.
        bogus = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.addCleanup(bogus.close)
        bogus.connect(sock_path)
        bogus.sendall(struct.pack(">HHI", rr.UC3H_OPEN, 0, 999999))
        self.assertEqual(_recv_host_msg(bogus)[0], rr.UC3H_CLOSED)

        # Broken mux_port records fatal_error, closes listeners, and retires active sessions.
        linux_mux.close()
        t.join(timeout=2)
        self.assertIsNotNone(relay.fatal_error)
        self.assertEqual(_recv_host_msg(c2)[0], rr.UC3H_CLOSED)

    def test_mid_packet_pressure_close_and_closing_timeout_quarantine(self):
        host_mux, linux_mux = socket.socketpair()
        self.addCleanup(host_mux.close)
        self.addCleanup(linux_mux.close)
        relay = rr.MuxRelay(host_mux, [])
        client_sock, peer_sock = socket.socketpair()
        self.addCleanup(client_sock.close)
        self.addCleanup(peer_sock.close)
        conn = rr._ClientConn(sock=client_sock)
        relay.clients[client_sock.fileno()] = conn
        conn.channel_id = 1
        conn.epoch = 9
        relay.active_channels[1] = conn

        # Simulate half-sent outbound packet in out_buf -> mid_packet_tx = True
        pkt = rr.pack_host_msg(rr.UC3H_RESIZED, struct.pack(">HHH", 80, 60, 0))
        conn.out_buf.extend(pkt[3:])
        conn.out_pkt_sizes.append([len(pkt) - 3, len(pkt)])
        conn.mid_packet_tx = True
        relay.total_out_bytes = len(conn.out_buf)
        relay._queue_uc3(conn, b"X" * (rr.MAX_CLIENT_OUT_BYTES + 1))
        # Socket closed without corrupting mid-packet bytes by appending UC3H_CLOSED!
        self.assertNotIn(1, relay.active_channels)
        self.assertIn(1, relay.closing_channels)

        # Missing RESET_ACK past deadline quarantines channel 1!
        ep, _dl = relay.closing_channels[1]
        relay.closing_channels[1] = (ep, time.monotonic() - 1.0)
        relay._check_deadlines(time.monotonic())
        self.assertIn(1, relay.quarantined_channels)
        self.assertEqual(relay._alloc_channel(), 2)

    def test_wave_e_resize_refusal_stalls_reset_ack_epoch_and_close_reasons(self):
        # 1) 2100x600 resize returns recoverable UC3H_RESIZED rollback without MUX_CLOSE or session teardown.
        mux_out = []
        uc3_out = []
        sess = rr.RfbSession(
            channel_id=1,
            epoch=1,
            session_id=1,
            generation=1,
            app_id="geany",
            width=512,
            height=384,
            pixel_depth=32,
            send_mux=lambda ch, ep, fl, pl=b"": mux_out.append((ch, ep, fl, pl)),
            send_uc3=lambda data: uc3_out.append(data),
        )
        sess.on_mux_ready()
        sess.on_mux_data(rr.RFB_VERSION_38)
        sess.on_mux_data(b"\x01\x01")
        sess.on_mux_data(b"\x00\x00\x00\x00")
        sess.on_mux_data(struct.pack(">HH16sI", 512, 384, b"\x00" * 16, 0))
        mux_out.clear()
        sess.on_uc3_message(rr.UC3H_RESIZE, 7, struct.pack(">HHBB", 2100, 600, 32, 0))
        self.assertFalse(sess.closed)
        self.assertEqual(sess.desired_size, (512, 384))
        self.assertFalse(any(fl & rr.UC3_MUX_CLOSE for _c, _e, fl, _p in mux_out))
        self.assertEqual(len(uc3_out), 1)
        mtype, _fl, mlen = struct.unpack_from(">HHI", uc3_out[0], 0)
        self.assertEqual((mtype, mlen), (rr.UC3H_RESIZED, 6))
        self.assertEqual(struct.unpack_from(">HHH", uc3_out[0], 8), (512, 384, 0))

        # 2) Ordinary DesktopSize (512x384 -> 520x384) announces RESIZED and emits FRAME once confirmed + fresh Raw pixels.
        uc3_out.clear()
        ds_msg = (
            struct.pack(">BBH", rr.RFB_S2C_FB_UPDATE, 0, 2)
            + struct.pack(">HHHHi", 0, 0, 520, 384, rr.RFB_ENC_DESKTOP_SIZE)
            + struct.pack(">HHHHi", 0, 0, 520, 384, rr.RFB_ENC_RAW)
            + (b"\x10\x20\x30\xff" * (520 * 384))
        )
        sess.on_mux_data(ds_msg)
        self.assertEqual((sess.fb_w, sess.fb_h, sess.width, sess.height), (520, 384, 520, 384))
        msg_types = [struct.unpack_from(">HHI", pkt, 0)[0] for pkt in uc3_out]
        self.assertEqual(msg_types, [rr.UC3H_RESIZED])
        sess.on_uc3_message(rr.UC3H_RESIZE, 8, struct.pack(">HHBB", 520, 384, 32, 0))
        msg_types = [struct.unpack_from(">HHI", pkt, 0)[0] for pkt in uc3_out]
        self.assertIn(rr.UC3H_FRAME, msg_types)

        # 3) Early 560x400 resize before slow 512x384 ServerInit never stalls after handshake completes.
        uc3_slow = []
        mux_slow = []
        sess_slow = rr.RfbSession(
            channel_id=1,
            epoch=1,
            session_id=1,
            generation=1,
            app_id="firefox",
            width=512,
            height=384,
            pixel_depth=32,
            send_mux=lambda ch, ep, fl, pl=b"": mux_slow.append((ch, ep, fl, pl)),
            send_uc3=lambda data: uc3_slow.append(data),
        )
        sess_slow.on_mux_ready()
        sess_slow.on_uc3_message(rr.UC3H_RESIZE, 1, struct.pack(">HHBB", 560, 400, 32, 0))
        # Must NOT expire pre-ServerInit!
        sess_slow.check_timeouts(time.monotonic() + 100.0)
        self.assertEqual(sess_slow.pending_resize, (560, 400, 1))
        sess_slow.on_mux_data(rr.RFB_VERSION_38)
        sess_slow.on_mux_data(b"\x01\x01")
        sess_slow.on_mux_data(b"\x00\x00\x00\x00")
        sess_slow.on_mux_data(struct.pack(">HH16sI", 512, 384, b"\x00" * 16, 0))
        self.assertTrue(sess_slow.pending_resize_deadline > 0.0)
        sess_slow.check_timeouts(sess_slow.pending_resize_deadline + 1.0)
        self.assertIsNone(sess_slow.pending_resize)
        self.assertEqual((sess_slow.width, sess_slow.height, sess_slow.desired_size), (512, 384, (512, 384)))
        self.assertTrue(any(struct.unpack_from(">HHI", pkt, 0)[0] == rr.UC3H_RESIZED for pkt in uc3_slow))

        # 4) Stale RESET_ACK | QUARANTINED for epoch 77 must NOT quarantine channel 1 while epoch 1 is active.
        # 5) Close reason propagation: clean CLOSE(0)->0, empty CLOSE->2, CLOSE(2)->2, MUX_ERROR->1.
        host_mux, linux_mux = socket.socketpair()
        self.addCleanup(host_mux.close)
        self.addCleanup(linux_mux.close)
        relay = rr.MuxRelay(host_mux, [])
        c1, p1 = socket.socketpair()
        self.addCleanup(c1.close)
        self.addCleanup(p1.close)
        conn = rr._ClientConn(sock=c1)
        relay.clients[c1.fileno()] = conn
        conn.channel_id = 1
        conn.epoch = 1
        relay.active_channels[1] = conn

        relay._handle_mux_frame(1, 77, rr.UC3_MUX_RESET_ACK | rr.UC3_MUX_QUARANTINED, b"stale")
        self.assertNotIn(1, relay.quarantined_channels)
        self.assertIn(1, relay.active_channels)

        cases = [
            (rr.UC3_MUX_CLOSE, b"", 2),
            (rr.UC3_MUX_CLOSE, struct.pack(">I", 0), 0),
            (rr.UC3_MUX_CLOSE, struct.pack(">I", 2), 2),
            (rr.UC3_MUX_ERROR, b"err", 1),
        ]
        for flags, payload, exp_reason in cases:
            cs, ps = socket.socketpair()
            self.addCleanup(cs.close)
            self.addCleanup(ps.close)
            rc = rr._ClientConn(sock=cs)
            relay.clients[cs.fileno()] = rc
            rc.channel_id = 2
            rc.epoch = 5
            relay.active_channels[2] = rc
            relay.closing_channels.pop(2, None)
            relay.quarantined_channels.discard(2)
            relay._handle_mux_frame(2, 5, flags, payload)
            relay._flush_writes()
            msg_type, _flags, got_pay = _recv_host_msg(ps)
            self.assertEqual((msg_type, struct.unpack(">I", got_pay)[0]), (rr.UC3H_CLOSED, exp_reason))

    def test_wave_f_budget_resize_refusal_and_short_write_close(self):
        # 1) P0: Two clients near 128 MiB aggregate budget; growing peer 1 exceeds 128 MiB ->
        # recoverable UC3H_RESIZED keeping 512x384, no MUX_CLOSE, input/frames keep working,
        # and after peer 2 releases space peer 1 grows cleanly.
        total_reserved = [0]

        def reserve(old_b: int, new_b: int) -> bool:
            delta = new_b - old_b
            if delta > 0 and total_reserved[0] + delta > rr.MAX_AGGREGATE_FB_BYTES:
                return False
            total_reserved[0] = max(0, total_reserved[0] + delta)
            return True

        mux1, uc3_1, mux2, uc3_2 = [], [], [], []
        peer2 = rr.RfbSession(
            channel_id=2, epoch=1, session_id=2, generation=1, app_id="firefox",
            width=2048, height=2048, pixel_depth=32,
            send_mux=lambda c, e, f, p=b"": mux2.append((c, e, f, p)),
            send_uc3=lambda d: uc3_2.append(d),
            reserve_fb=reserve,
        )
        # Fill 126 MiB with ten 2048x1536 reservations (simulate peer 2 holding 125 MiB).
        self.assertTrue(reserve(0, rr.MAX_AGGREGATE_FB_BYTES - 8 * 1024 * 1024))
        total_reserved[0] -= 0
        # Peer 1 opens at 512x384 (786,432 B <= 8 MiB left).
        peer1 = rr.RfbSession(
            channel_id=1, epoch=1, session_id=1, generation=1, app_id="geany",
            width=512, height=384, pixel_depth=32,
            send_mux=lambda c, e, f, p=b"": mux1.append((c, e, f, p)),
            send_uc3=lambda d: uc3_1.append(d),
            reserve_fb=reserve,
        )
        peer1.on_mux_ready()
        peer1.on_mux_data(rr.RFB_VERSION_38 + b"\x01\x01" + b"\x00\x00\x00\x00")
        peer1.on_mux_data(struct.pack(">HH16sI", 512, 384, b"\x00" * 16, 0))
        self.assertEqual((peer1.fb_w, peer1.fb_h), (512, 384))

        # Request 1600x1400 (8,960,000 B > 8 MiB remaining) -> recoverable refusal BEFORE SetDesktopSize!
        mux1.clear()
        uc3_1.clear()
        peer1.on_uc3_message(rr.UC3H_RESIZE, 9, struct.pack(">HHBB", 1600, 1400, 32, 0))
        self.assertFalse(peer1.closed)
        self.assertEqual((peer1.width, peer1.height, peer1.fb_w, peer1.fb_h), (512, 384, 512, 384))
        self.assertFalse(any(f & rr.UC3_MUX_CLOSE for _, _, f, _ in mux1))
        self.assertFalse(any(f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_SET_DESKTOP_SIZE]) for _, _, f, p in mux1))
        self.assertTrue(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_RESIZED and struct.unpack_from(">HHH", d, 8) == (512, 384, 0) for d in uc3_1))

        # Verify frames & input still flow on peer1!
        uc3_1.clear()
        mux1.clear()
        peer1.on_uc3_message(rr.UC3H_FOCUS, 0, b"\x01")
        peer1.on_uc3_message(rr.UC3H_INPUT, 0, struct.pack(">BBBBHBB", rr.UC3_INPUT_KEY_DOWN, 0, 0, 0, 0x0000, ord("a"), 0))
        self.assertTrue(any(f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_KEY_EVENT]) for _, _, f, p in mux1))
        fbu_1x1 = struct.pack(">BBH", rr.RFB_S2C_FB_UPDATE, 0, 1) + struct.pack(">HHHHi", 0, 0, 1, 1, rr.RFB_ENC_RAW) + b"\x11\x22\x33\xff"
        peer1.on_mux_data(fbu_1x1)
        self.assertTrue(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_FRAME for d in uc3_1))
        peer1.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", peer1.revision))

        # Free peer2's held reservation -> peer1 now grows cleanly to 1600x1400!
        self.assertTrue(reserve(rr.MAX_AGGREGATE_FB_BYTES - 8 * 1024 * 1024, 0))
        peer2.release_resources()
        mux1.clear()
        peer1.on_uc3_message(rr.UC3H_RESIZE, 10, struct.pack(">HHBB", 1600, 1400, 32, 0))
        self.assertEqual((peer1.width, peer1.height), (1600, 1400))
        self.assertEqual(peer1.pending_resize, (1600, 1400, 10))
        peer1.release_resources()

        # 2) P1: Short write (10/32 bytes of UC3H_FRAME) + clean MUX_CLOSE(0) and crash MUX_CLOSE(2)
        # preserve remaining 22 bytes + append 12-byte UC3H_CLOSED(reason) cleanly.
        for close_flags, pay, exp_reason in (
            (rr.UC3_MUX_CLOSE, struct.pack(">I", 0), 0),
            (rr.UC3_MUX_CLOSE, struct.pack(">I", 2), 2),
        ):
            host_mux, linux_mux = socket.socketpair()
            self.addCleanup(host_mux.close)
            self.addCleanup(linux_mux.close)
            relay = rr.MuxRelay(host_mux, [])
            cs, ps = socket.socketpair()
            self.addCleanup(cs.close)
            self.addCleanup(ps.close)
            # Shrink cs send buffer + monkeypatch cs.send via wrapper to force exact 10-byte short write!
            rc = rr._ClientConn(sock=cs)
            relay.clients[cs.fileno()] = rc
            rc.channel_id = 1
            rc.epoch = 1
            relay.active_channels[1] = rc
            frame_pkt = rr.pack_host_msg(rr.UC3H_FRAME, b"\xAA" * 24)  # 8 + 24 = 32 bytes
            self.assertEqual(len(frame_pkt), 32)
            relay._queue_uc3(rc, frame_pkt)
            # Simulate exact 10-byte partial send by consuming 10 bytes as if cs.send returned 10.
            sent = 10
            ps_first = frame_pkt[:sent]
            del rc.out_buf[:sent]
            relay.total_out_bytes -= sent
            rc.out_pkt_sizes[0][0] -= sent
            rc.mid_packet_tx = True

            relay._handle_mux_frame(1, 1, close_flags, pay)
            self.assertTrue(rc.closing_on_flush)
            relay._flush_writes()
            ps_rest = ps.recv(64)
            all_bytes = ps_first + ps_rest
            self.assertEqual(len(all_bytes), 44)
            m1, _f1, l1 = struct.unpack_from(">HHI", all_bytes, 0)
            self.assertEqual((m1, l1, all_bytes[8:32]), (rr.UC3H_FRAME, 24, b"\xAA" * 24))
            m2, _f2, l2 = struct.unpack_from(">HHI", all_bytes, 32)
            self.assertEqual((m2, l2, struct.unpack_from(">I", all_bytes, 40)[0]), (rr.UC3H_CLOSED, 4, exp_reason))

    def test_wave_g_delayed_over_budget_resize_after_refusal_and_timeout(self):
        def _ext_eds(x_reason: int, y_status: int, w: int, h: int, raw_extra: bool = False) -> bytes:
            rects = 2 if raw_extra else 1
            out = (
                struct.pack(">BBH", rr.RFB_S2C_FB_UPDATE, 0, rects)
                + struct.pack(">HHHHi", x_reason, y_status, w, h, rr.RFB_ENC_EXTENDED_DESKTOP_SIZE)
                + struct.pack(">Bxxx", 1)
                + struct.pack(">IHHHHI", 1, 0, 0, w, h, 0)
            )
            if raw_extra:
                out += struct.pack(">HHHHi", 0, 0, 2, 2, rr.RFB_ENC_RAW) + (b"\x10\x20\x30\xff" * 4)
            return out

        for scenario in ("refusal_then_delayed_x0", "timeout_then_delayed_x1y0"):
            cap = 10 * 1024 * 1024
            reserved = [0]

            def reserve(old_b: int, new_b: int) -> bool:
                delta = new_b - old_b
                if delta > 0 and reserved[0] + delta > cap:
                    return False
                reserved[0] = max(0, reserved[0] + delta)
                return True

            def make_client(ch: int, sid: int, mux_q: list, uc3_q: list):
                s = rr.RfbSession(
                    channel_id=ch, epoch=1, session_id=sid, generation=1, app_id="geany",
                    width=512, height=384, pixel_depth=32,
                    send_mux=lambda c, e, f, p=b"", q=mux_q: q.append((c, e, f, p)),
                    send_uc3=lambda d, q=uc3_q: q.append(d),
                    reserve_fb=reserve,
                )
                s.on_mux_ready()
                s.on_mux_data(rr.RFB_VERSION_38 + b"\x01\x01\x00\x00\x00\x00")
                s.on_mux_data(struct.pack(">HH16sI", 512, 384, b"\x00" * 16, 0))
                s.on_mux_data(_ext_eds(0, 0, 512, 384, raw_extra=True))
                s.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", s.revision))
                s.on_uc3_message(rr.UC3H_FOCUS, 0, b"\x01")
                return s

            mux_a, uc3_a, mux_b, uc3_b = [], [], [], []
            a = make_client(1, 1, mux_a, uc3_a)
            b = make_client(2, 2, mux_b, uc3_b)
            # 1) A grows 512x384 -> 1536x1152 (7,077,888 B; total ~7.86 MiB <= 10 MiB).
            a.on_uc3_message(rr.UC3H_RESIZE, 1, struct.pack(">HHBB", 1536, 1152, 32, 0))
            self.assertIsNotNone(a.inflight_resize)
            # 2) Trigger refusal (x=1, y=4) or timeout on A; reservation stays ambiguous until expiry!
            if scenario == "refusal_then_delayed_x0":
                a.on_mux_data(_ext_eds(1, 4, 512, 384))
            else:
                a.check_timeouts(a.inflight_resize[3] + 0.1)
            a.on_uc3_message(rr.UC3H_RESIZE, 2, struct.pack(">HHBB", 512, 384, 32, 0))
            if a.pending_credit_rev is not None:
                a.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", a.pending_credit_rev))
            self.assertGreater(a.ambiguous_resize_bytes, 0)
            # Competing B cannot steal during the ambiguous window.
            b.on_uc3_message(rr.UC3H_RESIZE, 1, struct.pack(">HHBB", 1536, 1152, 32, 0))
            self.assertEqual((b.width, b.height), (512, 384))

            # 3) Ambiguous window expires -> B takes 1536x1152 cleanly.
            a.check_timeouts(a.ambiguous_resize_until + 0.1)
            self.assertLessEqual(reserved[0], cap)
            b.on_uc3_message(rr.UC3H_RESIZE, 2, struct.pack(">HHBB", 1536, 1152, 32, 0))
            self.assertEqual((b.width, b.height), (1536, 1152))

            # 4) Delayed over-budget announcement + Raw/CopyRect damage arrives on A!
            mux_a.clear()
            uc3_a.clear()
            if scenario == "refusal_then_delayed_x0":
                a.on_mux_data(_ext_eds(0, 0, 1536, 1152, raw_extra=True))
            else:
                a.on_mux_data(_ext_eds(1, 0, 1536, 1152, raw_extra=True))
            # Even CopyRect over the delayed 1536x1152 surface must discard without crash/close.
            over_copy = (
                struct.pack(">BBH", rr.RFB_S2C_FB_UPDATE, 0, 1)
                + struct.pack(">HHHHi", 800, 600, 32, 32, rr.RFB_ENC_COPYRECT)
                + struct.pack(">HH", 0, 0)
            )
            a.on_mux_data(over_copy)
            self.assertFalse(a.closed)
            self.assertEqual((a.fb_w, a.fb_h), (512, 384))
            self.assertEqual(a.over_budget_server_size, (1536, 1152))
            self.assertLessEqual(reserved[0], cap)
            self.assertFalse(any(f & rr.UC3_MUX_CLOSE for _, _, f, _ in mux_a))
            self.assertFalse(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_CLOSED for d in uc3_a))
            self.assertTrue(any(f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_SET_DESKTOP_SIZE]) for _, _, f, p in mux_a))

            # 5) Server echoes restored 512x384 + full live damage; A presents and resumes input/frames!
            uc3_a.clear()
            mux_a.clear()
            full_512 = (
                struct.pack(">BBH", rr.RFB_S2C_FB_UPDATE, 0, 2)
                + struct.pack(">HHHHi", 1, 0, 512, 384, rr.RFB_ENC_EXTENDED_DESKTOP_SIZE)
                + struct.pack(">Bxxx", 1)
                + struct.pack(">IHHHHI", 1, 0, 0, 512, 384, 0)
                + struct.pack(">HHHHi", 0, 0, 512, 384, rr.RFB_ENC_RAW)
                + (b"\x10\x20\x30\xff" * (512 * 384))
            )
            a.on_mux_data(full_512)
            self.assertIsNone(a.over_budget_server_size)
            self.assertTrue(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_FRAME for d in uc3_a))
            a.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", a.revision))
            self.assertFalse(a.recovery_active)
            a.on_uc3_message(rr.UC3H_INPUT, 0, struct.pack(">BBBBHBB", rr.UC3_INPUT_KEY_DOWN, 0, 0, 0, 0x0000, ord("z"), 0))
            self.assertTrue(any(f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_KEY_EVENT]) for _, _, f, p in mux_a))
            uc3_a.clear()
            a.on_mux_data(struct.pack(">BBH", rr.RFB_S2C_FB_UPDATE, 0, 1) + struct.pack(">HHHHi", 4, 4, 2, 2, rr.RFB_ENC_RAW) + (b"\x44\x55\x66\xff" * 4))
            self.assertTrue(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_FRAME for d in uc3_a))
            a.release_resources()
            b.release_resources()
            self.assertEqual(reserved[0], 0)

    def test_wave_h_over_budget_restore_failure_guards_input_and_recovers(self):
        def _ext_eds(x_reason: int, y_status: int, w: int, h: int, raw_extra: bool = False) -> bytes:
            rects = 2 if raw_extra else 1
            out = (
                struct.pack(">BBH", rr.RFB_S2C_FB_UPDATE, 0, rects)
                + struct.pack(">HHHHi", x_reason, y_status, w, h, rr.RFB_ENC_EXTENDED_DESKTOP_SIZE)
                + struct.pack(">Bxxx", 1)
                + struct.pack(">IHHHHI", 1, 0, 0, w, h, 0)
            )
            if raw_extra:
                out += struct.pack(">HHHHi", 0, 0, 2, 2, rr.RFB_ENC_RAW) + (b"\x10\x20\x30\xff" * 4)
            return out

        for restore_failure in ("second_refusal", "second_timeout"):
            cap = 10 * 1024 * 1024
            reserved = [0]

            def reserve(old_b: int, new_b: int) -> bool:
                delta = new_b - old_b
                if delta > 0 and reserved[0] + delta > cap:
                    return False
                reserved[0] = max(0, reserved[0] + delta)
                return True

            def make_client(ch: int, sid: int, mux_q: list, uc3_q: list):
                s = rr.RfbSession(
                    channel_id=ch, epoch=1, session_id=sid, generation=1, app_id="geany",
                    width=512, height=384, pixel_depth=32,
                    send_mux=lambda c, e, f, p=b"", q=mux_q: q.append((c, e, f, p)),
                    send_uc3=lambda d, q=uc3_q: q.append(d),
                    reserve_fb=reserve,
                )
                s.on_mux_ready()
                s.on_mux_data(rr.RFB_VERSION_38 + b"\x01\x01\x00\x00\x00\x00")
                s.on_mux_data(struct.pack(">HH16sI", 512, 384, b"\x00" * 16, 0))
                s.on_mux_data(_ext_eds(0, 0, 512, 384, raw_extra=True))
                s.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", s.revision))
                s.on_uc3_message(rr.UC3H_FOCUS, 0, b"\x01")
                return s

            mux_a, uc3_a, mux_b, uc3_b = [], [], [], []
            a = make_client(1, 1, mux_a, uc3_a)
            b = make_client(2, 2, mux_b, uc3_b)
            # Request growth -> initial refusal/timeout -> Mac acks 512x384 -> expiry -> B takes budget.
            a.on_uc3_message(rr.UC3H_RESIZE, 1, struct.pack(">HHBB", 1536, 1152, 32, 0))
            a.on_mux_data(_ext_eds(1, 4, 512, 384))
            a.on_uc3_message(rr.UC3H_RESIZE, 2, struct.pack(">HHBB", 512, 384, 32, 0))
            a.check_timeouts(a.ambiguous_resize_until + 0.1)
            b.on_uc3_message(rr.UC3H_RESIZE, 2, struct.pack(">HHBB", 1536, 1152, 32, 0))
            self.assertEqual((b.width, b.height), (1536, 1152))

            # Delayed over-budget EDS arrives while A holds a pressed key; release_all fires.
            a.on_uc3_message(rr.UC3H_INPUT, 0, struct.pack(">BBBBHBB", rr.UC3_INPUT_KEY_DOWN, 0, 0, 0, 0x0000, ord("k"), 0))
            mux_a.clear()
            uc3_a.clear()
            a.on_mux_data(_ext_eds(0, 0, 1536, 1152, raw_extra=True))
            self.assertEqual(a.over_budget_server_size, (1536, 1152))
            rel_msgs = [p for _, _, f, p in mux_a if f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_KEY_EVENT])]
            self.assertTrue(any(m[1] == 0 for m in rel_msgs))

            # Now simulate restore failure (second refusal x=1,y=4 OR restore timeout).
            mux_a.clear()
            if restore_failure == "second_refusal":
                a.on_mux_data(_ext_eds(1, 4, 1536, 1152))
            else:
                a.check_timeouts(a.inflight_resize[3] + 0.1)
            self.assertEqual(a.over_budget_server_size, (1536, 1152))

            # Blind input & clipboard while frozen/mismatched must NOT reach RFB.
            mux_a.clear()
            uc3_a.clear()
            a.on_uc3_message(rr.UC3H_INPUT, 0, struct.pack(">BBBBHBB", rr.UC3_INPUT_KEY_DOWN, 0, 0, 0, 0x0000, ord("a"), 0))
            a.on_uc3_message(rr.UC3H_INPUT, 0, struct.pack(">BBHHBB", rr.UC3_INPUT_POINTER_BUTTON, 0, 10, 10, 1, 0))
            a.on_uc3_message(rr.UC3H_CLIP_PUT, 0, b"blind-paste")
            self.assertFalse(any(
                f == rr.UC3_MUX_DATA and p[:1] in (bytes([rr.RFB_C2S_KEY_EVENT]), bytes([rr.RFB_C2S_POINTER_EVENT]), bytes([rr.RFB_C2S_CLIENT_CUT_TEXT]))
                for _, _, f, p in mux_a
            ))
            # Subsequent Raw updates while mismatched must emit zero frames.
            a.on_mux_data(struct.pack(">BBH", rr.RFB_S2C_FB_UPDATE, 0, 1) + struct.pack(">HHHHi", 0, 0, 2, 2, rr.RFB_ENC_RAW) + (b"\x11\x22\x33\xff" * 4))
            self.assertFalse(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_FRAME for d in uc3_a))

            # Advance past backoff while still over budget: restore SetDesktopSize must retry,
            # and same-size Mac UC3H_RESIZE must also re-issue SetDesktopSize.
            now = max(a.over_budget_retry_at, (a.inflight_resize[3] if a.inflight_resize else 0.0)) + 0.1
            mux_a.clear()
            a.check_timeouts(now)
            self.assertTrue(any(f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_SET_DESKTOP_SIZE]) for _, _, f, p in mux_a))
            if a.inflight_resize is not None:
                a.check_timeouts(a.inflight_resize[3] + 0.1)
            mux_a.clear()
            a.on_uc3_message(rr.UC3H_RESIZE, 9, struct.pack(">HHBB", 512, 384, 32, 0))
            self.assertTrue(any(f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_SET_DESKTOP_SIZE]) for _, _, f, p in mux_a))
            a.on_mux_data(_ext_eds(1, 4, 1536, 1152))

            # Retire B to free budget WITHOUT any server EDS; next timeout check adopts 1536x1152
            # and requests fresh pixels before permitting frames or input.
            b.release_resources()
            uc3_a.clear()
            mux_a.clear()
            a.check_timeouts(a.over_budget_retry_at + 0.1)
            self.assertIsNone(a.over_budget_server_size)
            self.assertEqual((a.fb_w, a.fb_h), (1536, 1152))
            self.assertFalse(a.has_pixels)
            self.assertTrue(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_RESIZED for d in uc3_a))
            self.assertFalse(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_FRAME for d in uc3_a))
            fbu_reqs = [p for _, _, f, p in mux_a if f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_FB_UPDATE_REQ])]
            self.assertTrue(any(req[1] == 0 and struct.unpack_from(">HH", req, 6) == (1536, 1152) for req in fbu_reqs))

            # Fresh full Raw pixels BEFORE guest confirmation must NOT emit oversized UC3H_FRAME!
            uc3_a.clear()
            a.on_mux_data(struct.pack(">BBH", rr.RFB_S2C_FB_UPDATE, 0, 1) + struct.pack(">HHHHi", 0, 0, 1536, 1152, rr.RFB_ENC_RAW) + (b"\x44\x55\x66\xff" * (1536 * 1152)))
            self.assertFalse(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_FRAME for d in uc3_a))
            # After guest registers 1536x1152, full frame emits at seq=11, and Present reopens input.
            a.on_uc3_message(rr.UC3H_RESIZE, 11, struct.pack(">HHBB", 1536, 1152, 32, 0))
            self.assertTrue(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_FRAME for d in uc3_a))
            a.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", a.revision))
            mux_a.clear()
            a.on_uc3_message(rr.UC3H_INPUT, 0, struct.pack(">BBBBHBB", rr.UC3_INPUT_KEY_DOWN, 0, 0, 0, 0x0000, ord("a"), 0))
            self.assertTrue(any(f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_KEY_EVENT]) for _, _, f, p in mux_a))
            a.release_resources()
            self.assertEqual(reserved[0], 0)

        # Also verify server EDS(1,0,512,384) restore WITHOUT Raw rects requires fresh full pixels + Present.
        mux_s, uc3_s = [], []
        sess = rr.RfbSession(
            channel_id=3, epoch=1, session_id=3, generation=1, app_id="geany",
            width=512, height=384, pixel_depth=32,
            send_mux=lambda c, e, f, p=b"": mux_s.append((c, e, f, p)),
            send_uc3=lambda d: uc3_s.append(d),
            reserve_fb=lambda old_b, new_b: new_b <= 512 * 384 * 4,
        )
        sess.on_mux_ready()
        sess.on_mux_data(rr.RFB_VERSION_38 + b"\x01\x01\x00\x00\x00\x00")
        sess.on_mux_data(struct.pack(">HH16sI", 512, 384, b"\x00" * 16, 0))
        sess.on_mux_data(_ext_eds(0, 0, 512, 384, raw_extra=True))
        sess.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", sess.revision))
        sess.on_uc3_message(rr.UC3H_FOCUS, 0, b"\x01")
        sess.on_mux_data(_ext_eds(0, 0, 1536, 1152, raw_extra=False))
        self.assertEqual(sess.over_budget_server_size, (1536, 1152))
        uc3_s.clear()
        mux_s.clear()
        sess.on_mux_data(_ext_eds(1, 0, 512, 384, raw_extra=False))
        self.assertIsNone(sess.over_budget_server_size)
        self.assertTrue(sess.recovery_active)
        self.assertFalse(sess.has_pixels)
        self.assertFalse(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_FRAME for d in uc3_s))
        fbu_reqs = [p for _, _, f, p in mux_s if f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_FB_UPDATE_REQ])]
        self.assertTrue(any(req[1] == 0 and struct.unpack_from(">HH", req, 6) == (512, 384) for req in fbu_reqs))
        # Partial 2x2 must not unblock frame or input.
        sess.on_mux_data(struct.pack(">BBH", rr.RFB_S2C_FB_UPDATE, 0, 1) + struct.pack(">HHHHi", 0, 0, 2, 2, rr.RFB_ENC_RAW) + (b"\x77\x88\x99\xff" * 4))
        self.assertFalse(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_FRAME for d in uc3_s))
        mux_s.clear()
        sess.on_uc3_message(rr.UC3H_INPUT, 0, struct.pack(">BBBBHBB", rr.UC3_INPUT_KEY_DOWN, 0, 0, 0, 0x0000, ord("b"), 0))
        self.assertFalse(any(f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_KEY_EVENT]) for _, _, f, p in mux_s))
        # Full 512x384 Raw emits frame, then Present reopens input!
        sess.on_mux_data(struct.pack(">BBH", rr.RFB_S2C_FB_UPDATE, 0, 1) + struct.pack(">HHHHi", 0, 0, 512, 384, rr.RFB_ENC_RAW) + (b"\x77\x88\x99\xff" * (512 * 384)))
        self.assertTrue(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_FRAME for d in uc3_s))
        sess.on_uc3_message(rr.UC3H_INPUT, 0, struct.pack(">BBBBHBB", rr.UC3_INPUT_KEY_DOWN, 0, 0, 0, 0x0000, ord("c"), 0))
        self.assertFalse(any(f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_KEY_EVENT]) for _, _, f, p in mux_s))
        sess.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", sess.revision))
        sess.on_uc3_message(rr.UC3H_INPUT, 0, struct.pack(">BBBBHBB", rr.UC3_INPUT_KEY_DOWN, 0, 0, 0, 0x0000, ord("c"), 0))
        self.assertTrue(any(f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_KEY_EVENT]) for _, _, f, p in mux_s))
        sess.release_resources()

    def test_wave_i_recovery_gates_guest_registration_full_pixels_and_present(self):
        def _ext_eds(x_reason: int, y_status: int, w: int, h: int) -> bytes:
            return (
                struct.pack(">BBH", rr.RFB_S2C_FB_UPDATE, 0, 1)
                + struct.pack(">HHHHi", x_reason, y_status, w, h, rr.RFB_ENC_EXTENDED_DESKTOP_SIZE)
                + struct.pack(">Bxxx", 1)
                + struct.pack(">IHHHHI", 1, 0, 0, w, h, 0)
            )

        def _fbu_raw(rects: list[tuple[int, int, int, int, bytes]]) -> bytes:
            out = bytearray(struct.pack(">BBH", rr.RFB_S2C_FB_UPDATE, 0, len(rects)))
            for x, y, w, h, px in rects:
                out.extend(struct.pack(">HHHHi", x, y, w, h, rr.RFB_ENC_RAW))
                out.extend(px * (w * h))
            return bytes(out)

        def _setup_pair():
            cap = 10 * 1024 * 1024
            reserved = [0]

            def reserve(old_b: int, new_b: int) -> bool:
                delta = new_b - old_b
                if delta > 0 and reserved[0] + delta > cap:
                    return False
                reserved[0] = max(0, reserved[0] + delta)
                return True

            def make_client(ch: int, sid: int, mux_q: list, uc3_q: list):
                s = rr.RfbSession(
                    channel_id=ch, epoch=1, session_id=sid, generation=1, app_id="geany",
                    width=512, height=384, pixel_depth=32,
                    send_mux=lambda c, e, f, p=b"", q=mux_q: q.append((c, e, f, p)),
                    send_uc3=lambda d, q=uc3_q: q.append(d),
                    reserve_fb=reserve,
                )
                s.on_mux_ready()
                s.on_mux_data(rr.RFB_VERSION_38 + b"\x01\x01\x00\x00\x00\x00")
                s.on_mux_data(struct.pack(">HH16sI", 512, 384, b"\x00" * 16, 0))
                s.on_mux_data(_ext_eds(0, 0, 512, 384))
                s.on_mux_data(_fbu_raw([(0, 0, 512, 384, b"\x10\x20\x30\xff")]))
                s.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", s.revision))
                s.on_uc3_message(rr.UC3H_FOCUS, 0, b"\x01")
                return s

            mux_a, uc3_a, mux_b, uc3_b = [], [], [], []
            a = make_client(1, 1, mux_a, uc3_a)
            b = make_client(2, 2, mux_b, uc3_b)
            # Trigger refusal -> Mac acknowledges 512x384 -> expiry -> B takes 1536x1152 -> A gets delayed 1536x1152 -> restore refused.
            a.on_uc3_message(rr.UC3H_RESIZE, 1, struct.pack(">HHBB", 1536, 1152, 32, 0))
            a.on_mux_data(_ext_eds(1, 4, 512, 384))
            a.on_uc3_message(rr.UC3H_RESIZE, 2, struct.pack(">HHBB", 512, 384, 32, 0))
            a.check_timeouts(a.ambiguous_resize_until + 0.1)
            b.on_uc3_message(rr.UC3H_RESIZE, 2, struct.pack(">HHBB", 1536, 1152, 32, 0))
            a.on_mux_data(_ext_eds(0, 0, 1536, 1152))
            a.on_mux_data(_ext_eds(1, 4, 1536, 1152))
            return a, b, mux_a, uc3_a, reserved

        # 1) Mac fails to confirm 1536x1152 -> bounded rollback to 512x384, zero oversized frames.
        a, b, mux_a, uc3_a, reserved = _setup_pair()
        b.release_resources()
        uc3_a.clear()
        mux_a.clear()
        a.check_timeouts(a.over_budget_retry_at + 0.1)
        self.assertEqual((a.fb_w, a.fb_h), (1536, 1152))
        self.assertEqual(a.recovery_wait_guest_size, (1536, 1152))
        # Even full server pixels must NOT emit an oversized frame while guest_size is still 512x384.
        a.on_mux_data(_fbu_raw([(0, 0, 1536, 1152, b"\x11\x22\x33\xff")]))
        self.assertFalse(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_FRAME for d in uc3_a))

        # Rollback deadline expires without UC3H_RESIZE -> shrink back cleanly to 512x384.
        uc3_a.clear()
        mux_a.clear()
        a.check_timeouts(a.recovery_guest_deadline + 0.1)
        self.assertIsNone(a.recovery_wait_guest_size)
        self.assertEqual((a.fb_w, a.fb_h), (512, 384))
        self.assertEqual(a.over_budget_server_size, (1536, 1152))
        self.assertEqual(a.recovery_guest_rejected_size, (1536, 1152))
        self.assertTrue(any(f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_SET_DESKTOP_SIZE]) for _, _, f, p in mux_a))
        self.assertFalse(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_CLOSED for d in uc3_a))
        # Subsequent timeout must NOT re-offer rejected 1536x1152.
        uc3_a.clear()
        a.on_mux_data(_ext_eds(1, 4, 1536, 1152))
        a.check_timeouts(a.over_budget_retry_at + 0.1)
        self.assertEqual((a.fb_w, a.fb_h), (512, 384))
        # Server returns 512x384 -> full pixels -> Present -> edit succeeds.
        uc3_a.clear()
        a.on_mux_data(_ext_eds(1, 0, 512, 384))
        a.on_mux_data(_fbu_raw([(0, 0, 512, 384, b"\x22\x33\x44\xff")]))
        self.assertTrue(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_FRAME for d in uc3_a))
        a.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", a.revision))
        mux_a.clear()
        a.on_uc3_message(rr.UC3H_INPUT, 0, struct.pack(">BBBBHBB", rr.UC3_INPUT_KEY_DOWN, 0, 0, 0, 0x0000, ord("a"), 0))
        self.assertTrue(any(f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_KEY_EVENT]) for _, _, f, p in mux_a))
        a.release_resources()
        self.assertEqual(reserved[0], 0)

        # 2) Split old 512x384 update across peer exit + partial Raw + CopyRect + DROPPED Present + BUSY delay.
        a, b, mux_a, uc3_a, reserved = _setup_pair()
        old_split = _fbu_raw([(0, 0, 512, 384, b"\x55\x66\x77\xff")])
        a.on_mux_data(old_split[:4096])
        self.assertEqual(a._fbu_remaining, 1)
        b.release_resources()
        # Budget is now free, but old update is mid-stream -> must NOT switch fb mid-update!
        a.check_timeouts(a.over_budget_retry_at + 0.1)
        self.assertEqual((a.fb_w, a.fb_h), (512, 384))
        self.assertEqual(a._fbu_remaining, 1)
        # Finish old update (still over budget while discarding, zero frames emitted).
        uc3_a.clear()
        a.on_mux_data(old_split[4096:])
        self.assertIsNone(a._fbu_remaining)
        self.assertFalse(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_FRAME for d in uc3_a))

        # Next timeout check adopts 1536x1152 safely when _fbu_remaining is None.
        uc3_a.clear()
        mux_a.clear()
        a.check_timeouts(a.over_budget_retry_at + 0.1)
        self.assertEqual((a.fb_w, a.fb_h), (1536, 1152))
        self.assertEqual(a.recovery_wait_guest_size, (1536, 1152))

        # Server sends partial 512x384 Raw + CopyRect from uninitialized (512,0) BEFORE guest confirms.
        a.on_mux_data(_fbu_raw([(0, 0, 512, 384, b"\x11\x22\x33\xff")]))
        copy_uninit = (
            struct.pack(">BBH", rr.RFB_S2C_FB_UPDATE, 0, 1)
            + struct.pack(">HHHHi", 512, 384, 512, 384, rr.RFB_ENC_COPYRECT)
            + struct.pack(">HH", 512, 0)
        )
        a.on_mux_data(copy_uninit)
        # Guest now registers 1536x1152 at seq=3 (simulating BUSY retry success).
        uc3_a.clear()
        a.on_uc3_message(rr.UC3H_RESIZE, 3, struct.pack(">HHBB", 1536, 1152, 32, 0))
        # Must NOT emit a partially-black 1536x1152 FULL frame yet!
        self.assertFalse(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_FRAME for d in uc3_a))
        self.assertIsNotNone(a.recovery_fresh_mask)
        # Input/clipboard still blocked.
        mux_a.clear()
        a.on_uc3_message(rr.UC3H_INPUT, 0, struct.pack(">BBBBHBB", rr.UC3_INPUT_KEY_DOWN, 0, 0, 0, 0x0000, ord("x"), 0))
        a.on_uc3_message(rr.UC3H_CLIP_PUT, 0, b"nope")
        self.assertFalse(any(f == rr.UC3_MUX_DATA and p[:1] in (bytes([rr.RFB_C2S_KEY_EVENT]), bytes([rr.RFB_C2S_CLIENT_CUT_TEXT])) for _, _, f, p in mux_a))

        # Supply remaining rectangles covering 1536x1152 with non-black b"\x11\x22\x33\xff".
        rest_fbu = _fbu_raw([
            (512, 0, 1024, 384, b"\x11\x22\x33\xff"),
            (0, 384, 1536, 768, b"\x11\x22\x33\xff"),
        ])
        a.on_mux_data(rest_fbu)
        frames = [d for d in uc3_a if struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_FRAME]
        self.assertEqual(len(frames), 1)
        _mt, fflags, plen = struct.unpack_from(">HHI", frames[0], 0)
        self.assertEqual(fflags, 3)
        fpay = frames[0][8 : 8 + plen]
        pix_arr = np.frombuffer(fpay[20:], dtype=np.uint8).reshape(1536 * 1152, 4)
        self.assertTrue(bool(np.all(pix_arr == np.array([0xFF, 0x33, 0x22, 0x11], dtype=np.uint8))))

        # Before Present (and across Pause + DROPPED Present + Resume), input/clipboard remain blocked.
        mux_a.clear()
        a.on_uc3_message(rr.UC3H_INPUT, 0, struct.pack(">BBBBHBB", rr.UC3_INPUT_KEY_DOWN, 0, 0, 0, 0x0000, ord("y"), 0))
        self.assertFalse(any(f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_KEY_EVENT]) for _, _, f, p in mux_a))
        a.on_uc3_message(rr.UC3H_PAUSE, 0, b"\x01")
        a.on_uc3_message(rr.UC3H_PRESENT, rr.UC3H_PRESENT_DROPPED, struct.pack(">I", a.revision))
        self.assertTrue(a.recovery_active)
        uc3_a.clear()
        a.on_uc3_message(rr.UC3H_PAUSE, 0, b"\x00")
        self.assertTrue(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_FRAME for d in uc3_a))
        mux_a.clear()
        a.on_uc3_message(rr.UC3H_INPUT, 0, struct.pack(">BBBBHBB", rr.UC3_INPUT_KEY_DOWN, 0, 0, 0, 0x0000, ord("y"), 0))
        self.assertFalse(any(f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_KEY_EVENT]) for _, _, f, p in mux_a))

        # Matching non-dropped Present clears recovery and unlocks edit + clipboard!
        a.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", a.revision))
        self.assertFalse(a.recovery_active)
        a.on_uc3_message(rr.UC3H_INPUT, 0, struct.pack(">BBBBHBB", rr.UC3_INPUT_KEY_DOWN, 0, 0, 0, 0x0000, ord("e"), 0))
        a.on_uc3_message(rr.UC3H_CLIP_PUT, 0, b"ok")
        self.assertTrue(any(f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_KEY_EVENT]) for _, _, f, p in mux_a))
        self.assertTrue(any(f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_CLIENT_CUT_TEXT]) for _, _, f, p in mux_a))
        a.release_resources()
        self.assertEqual(reserved[0], 0)

        # 3) Recovery offer superseded by a newer guest UC3H_RESIZE(800x600).
        a, b, mux_a, uc3_a, reserved = _setup_pair()
        b.release_resources()
        a.check_timeouts(a.over_budget_retry_at + 0.1)
        self.assertEqual(a.recovery_wait_guest_size, (1536, 1152))
        mux_a.clear()
        uc3_a.clear()
        a.on_uc3_message(rr.UC3H_RESIZE, 4, struct.pack(">HHBB", 800, 600, 32, 0))
        self.assertIsNone(a.recovery_wait_guest_size)
        self.assertEqual(a.guest_size, (800, 600))
        self.assertTrue(any(f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_SET_DESKTOP_SIZE]) for _, _, f, p in mux_a))
        a.on_mux_data(_ext_eds(1, 0, 800, 600))
        a.on_mux_data(_fbu_raw([(0, 0, 800, 600, b"\x99\x88\x77\xff")]))
        self.assertTrue(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_FRAME for d in uc3_a))
        a.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", a.revision))
        self.assertFalse(a.recovery_active)
        a.release_resources()
        self.assertEqual(reserved[0], 0)

    def test_wave_j_affordable_late_resize_and_superseding_timeout(self):
        def _ext_eds(x_reason: int, y_status: int, w: int, h: int) -> bytes:
            return (
                struct.pack(">BBH", rr.RFB_S2C_FB_UPDATE, 0, 1)
                + struct.pack(">HHHHi", x_reason, y_status, w, h, rr.RFB_ENC_EXTENDED_DESKTOP_SIZE)
                + struct.pack(">Bxxx", 1)
                + struct.pack(">IHHHHI", 1, 0, 0, w, h, 0)
            )

        def _ds(w: int, h: int) -> bytes:
            return (
                struct.pack(">BBH", rr.RFB_S2C_FB_UPDATE, 0, 1)
                + struct.pack(">HHHHi", 0, 0, w, h, rr.RFB_ENC_DESKTOP_SIZE)
            )

        def _fbu_raw(w: int, h: int, px: bytes) -> bytes:
            return (
                struct.pack(">BBH", rr.RFB_S2C_FB_UPDATE, 0, 1)
                + struct.pack(">HHHHi", 0, 0, w, h, rr.RFB_ENC_RAW)
                + (px * (w * h))
            )

        def _make_single_512():
            mux_q, uc3_q = [], []
            s = rr.RfbSession(
                channel_id=1, epoch=1, session_id=1, generation=1, app_id="firefox",
                width=512, height=384, pixel_depth=32,
                send_mux=lambda c, e, f, p=b"": mux_q.append((c, e, f, p)),
                send_uc3=lambda d: uc3_q.append(d),
            )
            s.on_mux_ready()
            s.on_mux_data(rr.RFB_VERSION_38 + b"\x01\x01\x00\x00\x00\x00")
            s.on_mux_data(struct.pack(">HH16sI", 512, 384, b"\x00" * 16, 0))
            s.on_mux_data(_ext_eds(0, 0, 512, 384))
            s.on_mux_data(_fbu_raw(512, 384, b"\x10\x20\x30\xff"))
            s.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", s.revision))
            s.on_uc3_message(rr.UC3H_FOCUS, 0, b"\x01")
            return s, mux_q, uc3_q

        # Part A (Blocker 1): Single session, no competing peers:
        # 512x384 -> 844x619 (refusal OR timeout) -> 512x384 seq 2 + Present ->
        # late affordable 844x619 (EDS(0,0) and DesktopSize), both before and after ambiguous expiry.
        for initial_fail in ("refusal", "timeout"):
            for late_enc in ("eds", "desktop_size"):
                for expire_amb in (False, True):
                    for outcome in ("no_reply_rollback", "delayed_seq3_confirm"):
                        s, mux_q, uc3_q = _make_single_512()
                        s.on_uc3_message(rr.UC3H_RESIZE, 1, struct.pack(">HHBB", 844, 619, 32, 0))
                        if initial_fail == "refusal":
                            s.on_mux_data(_ext_eds(1, 4, 512, 384))
                        else:
                            s.check_timeouts(s.inflight_resize[3] + 0.1)
                        s.on_uc3_message(rr.UC3H_RESIZE, 2, struct.pack(">HHBB", 512, 384, 32, 0))
                        if s.pending_credit_rev is not None:
                            s.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", s.pending_credit_rev))
                        # Normal Present at 512x384 leaves steady state until late 844x619 arrives.
                        if expire_amb:
                            s.check_timeouts(s.ambiguous_resize_until + 0.1)

                        # Deliver late affordable 844x619 server resize!
                        uc3_q.clear()
                        mux_q.clear()
                        s.on_uc3_message(rr.UC3H_INPUT, 0, struct.pack(">BBBBHBB", rr.UC3_INPUT_KEY_DOWN, 0, 0, 0, 0x0000, ord("h"), 0))
                        mux_q.clear()
                        s.on_mux_data(_ext_eds(0, 0, 844, 619) if late_enc == "eds" else _ds(844, 619))
                        self.assertTrue(s.recovery_active)
                        self.assertEqual(s.recovery_wait_guest_size, (844, 619))
                        self.assertGreater(s.recovery_guest_deadline, 0.0)
                        self.assertTrue(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_RESIZED for d in uc3_q))

                        # Input & clipboard blocked before fresh pixels and before registration.
                        mux_q.clear()
                        s.on_uc3_message(rr.UC3H_INPUT, 0, struct.pack(">BBBBHBB", rr.UC3_INPUT_KEY_DOWN, 0, 0, 0, 0x0000, ord("a"), 0))
                        s.on_uc3_message(rr.UC3H_INPUT, 0, struct.pack(">BBHHBB", rr.UC3_INPUT_POINTER_BUTTON, 0, 10, 10, 1, 0))
                        s.on_uc3_message(rr.UC3H_CLIP_PUT, 0, b"blind")
                        s.on_uc3_message(rr.UC3H_CLIP_ARM_COPY, 12, b"")
                        self.assertFalse(any(
                            f == rr.UC3_MUX_DATA and p[:1] in (bytes([rr.RFB_C2S_KEY_EVENT]), bytes([rr.RFB_C2S_POINTER_EVENT]), bytes([rr.RFB_C2S_CLIENT_CUT_TEXT]))
                            for _, _, f, p in mux_q
                        ))
                        self.assertEqual(s.clip_req_id, 0)

                        # Deliver full 844x619 Raw pixels -> ZERO oversized UC3H_FRAME before guest confirms!
                        uc3_q.clear()
                        s.on_mux_data(_fbu_raw(844, 619, b"\x11\x22\x33\xff"))
                        self.assertFalse(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_FRAME for d in uc3_q))

                        if outcome == "no_reply_rollback":
                            mux_q.clear()
                            uc3_q.clear()
                            s.check_timeouts(s.recovery_guest_deadline + 0.1)
                            self.assertIsNone(s.recovery_wait_guest_size)
                            self.assertEqual((s.fb_w, s.fb_h), (512, 384))
                            self.assertEqual(s.over_budget_server_size, (844, 619))
                            self.assertFalse(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_CLOSED for d in uc3_q))
                            self.assertTrue(any(f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_SET_DESKTOP_SIZE]) for _, _, f, p in mux_q))
                            # Server restores 512x384 + full pixels -> Present -> edit succeeds.
                            uc3_q.clear()
                            s.on_mux_data(_ext_eds(1, 0, 512, 384))
                            s.on_mux_data(_fbu_raw(512, 384, b"\x44\x55\x66\xff"))
                            self.assertTrue(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_FRAME for d in uc3_q))
                            s.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", s.revision))
                            self.assertFalse(s.recovery_active)
                            mux_q.clear()
                            s.on_uc3_message(rr.UC3H_INPUT, 0, struct.pack(">BBBBHBB", rr.UC3_INPUT_KEY_DOWN, 0, 0, 0, 0x0000, ord("a"), 0))
                            self.assertTrue(any(f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_KEY_EVENT]) for _, _, f, p in mux_q))
                        else:
                            # Simulate two BUSY cycles / ticks before seq=3 confirmation succeeds.
                            s.check_timeouts(s.recovery_guest_deadline - 1.0)
                            self.assertFalse(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_FRAME for d in uc3_q))
                            s.on_uc3_message(rr.UC3H_RESIZE, 3, struct.pack(">HHBB", 844, 619, 32, 0))
                            frames = [d for d in uc3_q if struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_FRAME]
                            self.assertEqual(len(frames), 1)
                            _mt, fflags, plen = struct.unpack_from(">HHI", frames[0], 0)
                            self.assertEqual(fflags, 3)
                            pix = np.frombuffer(frames[0][8 : 8 + plen][20:], dtype=np.uint8).reshape(844 * 619, 4)
                            self.assertTrue(bool(np.all(pix == np.array([0xFF, 0x33, 0x22, 0x11], dtype=np.uint8))))
                            # Input stays blocked until matching non-dropped Present.
                            mux_q.clear()
                            s.on_uc3_message(rr.UC3H_INPUT, 0, struct.pack(">BBBBHBB", rr.UC3_INPUT_KEY_DOWN, 0, 0, 0, 0x0000, ord("b"), 0))
                            self.assertFalse(any(f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_KEY_EVENT]) for _, _, f, p in mux_q))
                            s.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", s.revision))
                            self.assertFalse(s.recovery_active)
                            s.on_uc3_message(rr.UC3H_INPUT, 0, struct.pack(">BBBBHBB", rr.UC3_INPUT_KEY_DOWN, 0, 0, 0, 0x0000, ord("b"), 0))
                            self.assertTrue(any(f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_KEY_EVENT]) for _, _, f, p in mux_q))
                        s.release_resources()

        # Part B (Blocker 2): Superseding resize timeout AND refusal during recovery both arm guest deadline.
        for sup_fail in ("timeout", "refusal"):
            mux_q, uc3_q = [], []
            s = rr.RfbSession(
                channel_id=1, epoch=1, session_id=1, generation=1, app_id="geany",
                width=512, height=384, pixel_depth=32,
                send_mux=lambda c, e, f, p=b"", q=mux_q: q.append((c, e, f, p)),
                send_uc3=lambda d, q=uc3_q: q.append(d),
            )
            s.on_mux_ready()
            s.on_mux_data(rr.RFB_VERSION_38 + b"\x01\x01\x00\x00\x00\x00")
            s.on_mux_data(struct.pack(">HH16sI", 512, 384, b"\x00" * 16, 0))
            s.on_mux_data(_ext_eds(0, 0, 512, 384))
            s.on_mux_data(_fbu_raw(512, 384, b"\x10\x20\x30\xff"))
            s.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", s.revision))
            s.on_uc3_message(rr.UC3H_FOCUS, 0, b"\x01")
            # Server adopts 1536x1152; guest supersedes with 800x600 at seq 4.
            s.on_mux_data(_ext_eds(0, 0, 1536, 1152))
            self.assertEqual(s.recovery_wait_guest_size, (1536, 1152))
            s.on_uc3_message(rr.UC3H_RESIZE, 4, struct.pack(">HHBB", 800, 600, 32, 0))
            self.assertEqual(s.guest_size, (800, 600))

            # Superseding 800x600 request fails (timeout OR refusal); relay offers 1536x1152 back AND arms deadline!
            uc3_q.clear()
            if sup_fail == "timeout":
                s.check_timeouts(s.inflight_resize[3] + 0.1)
            else:
                s.on_mux_data(_ext_eds(1, 4, 1536, 1152))
            self.assertEqual(s.recovery_wait_guest_size, (1536, 1152))
            self.assertGreater(s.recovery_guest_deadline, 0.0)
            self.assertTrue(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_RESIZED for d in uc3_q))

            # Withhold 1536x1152 confirmation; deliver complete 1536x1152 pixels -> ZERO frames/edits.
            uc3_q.clear()
            s.on_mux_data(_fbu_raw(1536, 1152, b"\x22\x33\x44\xff"))
            self.assertFalse(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_FRAME for d in uc3_q))

            # Rollback deadline expires -> shrinks to latest guest_size 800x600 and drives SetDesktopSize(800, 600)!
            mux_q.clear()
            s.check_timeouts(s.recovery_guest_deadline + 0.1)
            self.assertEqual((s.fb_w, s.fb_h), (800, 600))
            self.assertEqual(s.recovery_guest_rejected_size, (1536, 1152))
            self.assertTrue(any(f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_SET_DESKTOP_SIZE]) for _, _, f, p in mux_q))

            # Server returns 800x600 + full pixels -> FRAME -> Present -> edit succeeds!
            uc3_q.clear()
            s.on_mux_data(_ext_eds(1, 0, 800, 600))
            s.on_mux_data(_fbu_raw(800, 600, b"\x55\x66\x77\xff"))
            self.assertTrue(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_FRAME for d in uc3_q))
            s.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", s.revision))
            self.assertFalse(s.recovery_active)
            mux_q.clear()
            s.on_uc3_message(rr.UC3H_INPUT, 0, struct.pack(">BBBBHBB", rr.UC3_INPUT_KEY_DOWN, 0, 0, 0, 0x0000, ord("c"), 0))
            self.assertTrue(any(f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_KEY_EVENT]) for _, _, f, p in mux_q))
            s.release_resources()

    def test_wave_h_focus_loss_finishes_menu_clock_owner(self):
        menu = MenuClock()
        mux_a, mux_b = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
        uc3_a, uc3_b = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
        relay = rr.MuxRelay(mux_a, [], {"geany": []}, menu=menu)
        try:
            conn = rr._ClientConn(sock=uc3_a)
            relay.clients[uc3_a.fileno()] = conn
            open_pay = struct.pack(">IIHHBB", 1, 1, 512, 384, 32, 5) + b"geany"
            relay._handle_uc3_frame(conn, rr.UC3H_OPEN, 0, open_pay)
            relay._handle_uc3_frame(conn, rr.UC3H_FOCUS, 0, b"\x01")
            relay._handle_uc3_frame(conn, rr.UC3H_MENU, 0, b"\x01")
            t0 = time.monotonic()
            self.assertIn(("uc3", conn.channel_id, conn.epoch), menu.until)
            self.assertFalse(menu.expired(t0, t0 + 50))

            # Unpaired blur (FOCUS(0) without MENU(0)) must clear that channel's MenuClock entry
            # so inactivity checks expire normally at +50s rather than stalling until +120s.
            relay._handle_uc3_frame(conn, rr.UC3H_FOCUS, 0, b"\x00")
            self.assertNotIn(("uc3", conn.channel_id, conn.epoch), menu.until)
            self.assertTrue(menu.expired(t0, t0 + 50))
        finally:
            relay._drop_client(conn)
            for s in (mux_a, mux_b, uc3_b):
                try:
                    s.close()
                except OSError:
                    pass

    def test_wave_k_duplicate_eds_coalescing_and_late_rollback_reply(self):
        from unittest import mock

        def _ext_eds(x_reason: int, y_status: int, w: int, h: int) -> bytes:
            return (
                struct.pack(">BBH", rr.RFB_S2C_FB_UPDATE, 0, 1)
                + struct.pack(">HHHHi", x_reason, y_status, w, h, rr.RFB_ENC_EXTENDED_DESKTOP_SIZE)
                + struct.pack(">Bxxx", 1)
                + struct.pack(">IHHHHI", 1, 0, 0, w, h, 0)
            )

        def _eds_plus_raw(x_reason: int, y_status: int, w: int, h: int, px: bytes) -> bytes:
            return (
                struct.pack(">BBH", rr.RFB_S2C_FB_UPDATE, 0, 2)
                + struct.pack(">HHHHi", x_reason, y_status, w, h, rr.RFB_ENC_EXTENDED_DESKTOP_SIZE)
                + struct.pack(">Bxxx", 1)
                + struct.pack(">IHHHHI", 1, 0, 0, w, h, 0)
                + struct.pack(">HHHHi", 0, 0, w, h, rr.RFB_ENC_RAW)
                + (px * (w * h))
            )

        def _fbu_raw(w: int, h: int, px: bytes) -> bytes:
            return (
                struct.pack(">BBH", rr.RFB_S2C_FB_UPDATE, 0, 1)
                + struct.pack(">HHHHi", 0, 0, w, h, rr.RFB_ENC_RAW)
                + (px * (w * h))
            )

        now = [1000.0]
        with mock.patch.object(rr.time, "monotonic", side_effect=lambda: now[0]):
            # Part 1: Duplicate neatvnc-style EDS replies + 64 KiB split FBU + 100ms
            # check_timeouts must not renew recovery_guest_deadline or loop full updates.
            for mode in ("combined_eds_raw", "layout_then_eds_raw"):
                now[0] = 1000.0
                mux_q, uc3_q = [], []
                s = rr.RfbSession(
                    channel_id=1, epoch=1, session_id=1, generation=1, app_id="firefox",
                    width=512, height=384, pixel_depth=32,
                    send_mux=lambda c, e, f, p=b"", q=mux_q: q.append((c, e, f, p)),
                    send_uc3=lambda d, q=uc3_q: q.append(d),
                )
                s.on_mux_ready()
                s.on_mux_data(rr.RFB_VERSION_38 + b"\x01\x01\x00\x00\x00\x00")
                s.on_mux_data(struct.pack(">HH16sI", 512, 384, b"\x00" * 16, 0))
                s.on_mux_data(_eds_plus_raw(0, 0, 512, 384, b"\x10\x20\x30\xff"))
                s.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", s.revision))
                s.on_uc3_message(rr.UC3H_FOCUS, 0, b"\x01")

                uc3_q.clear()
                mux_q.clear()
                srv_geom = [844, 619]
                if mode == "combined_eds_raw":
                    payload = _eds_plus_raw(0, 0, 844, 619, b"\x11\x22\x33\xff")
                else:
                    payload = _ext_eds(0, 0, 844, 619)
                for off in range(0, len(payload), 65536):
                    s.on_mux_data(payload[off : off + 65536])
                    now[0] += 0.05
                    s.check_timeouts(now[0])

                self.assertEqual(s.recovery_wait_guest_size, (844, 619))
                first_deadline = s.recovery_guest_deadline
                self.assertGreater(first_deadline, 0.0)
                offers = [
                    d for d in uc3_q
                    if struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_RESIZED
                ]
                self.assertEqual(len(offers), 1)

                # Simulate neatvnc answering every non-incremental FBUpdateReq with EDS+Raw
                # across 3.0s while the Classic guest withholds 844x619 registration.
                non_inc_reqs = 0
                set_desktop_cmds = []
                while now[0] < first_deadline + 0.2:
                    msgs = _parse_rfb_client_msgs(
                        b"".join(p for _, _, f, p in mux_q if f == rr.UC3_MUX_DATA)
                    )
                    mux_q.clear()
                    responded = False
                    for m in msgs:
                        if m[0] == "SetDesktopSize":
                            set_desktop_cmds.append((m[1], m[2], now[0]))
                            srv_geom = [m[1], m[2]]
                        elif m[0] == "FramebufferUpdateRequest" and m[1] == 0:
                            non_inc_reqs += 1
                            rep = _eds_plus_raw(0, 0, srv_geom[0], srv_geom[1], b"\x11\x22\x33\xff")
                            for off in range(0, len(rep), 65536):
                                s.on_mux_data(rep[off : off + 65536])
                                s.check_timeouts(now[0])
                            responded = True
                    if s.recovery_wait_guest_size is not None:
                        self.assertEqual(s.recovery_guest_deadline, first_deadline)
                    if set_desktop_cmds:
                        break
                    if not responded:
                        now[0] += 0.1
                        s.check_timeouts(now[0])

                # Prompt rollback at first_deadline with exactly 1 offer and zero non-inc loop.
                offers = [
                    d for d in uc3_q
                    if struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_RESIZED
                ]
                resized_payloads = [struct.unpack_from(">HHH", d, 8)[:2] for d in offers]
                self.assertEqual(resized_payloads.count((844, 619)), 1)
                self.assertLessEqual(non_inc_reqs, 1)
                self.assertEqual([(w, h) for w, h, _ in set_desktop_cmds], [(512, 384)])
                self.assertLessEqual(set_desktop_cmds[0][2], first_deadline + 0.15)

                uc3_q.clear()
                s.on_mux_data(_eds_plus_raw(1, 0, 512, 384, b"\x44\x55\x66\xff"))
                self.assertTrue(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_FRAME for d in uc3_q))
                s.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", s.revision))
                self.assertFalse(s.recovery_active)
                mux_q.clear()
                s.on_uc3_message(rr.UC3H_INPUT, 0, struct.pack(">BBBBHBB", rr.UC3_INPUT_KEY_DOWN, 0, 0, 0, 0x0000, ord("k"), 0))
                self.assertTrue(any(f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_KEY_EVENT]) for _, _, f, p in mux_q))
                s.release_resources()

            # Part 2: Superseding 800x600 fails (timeout and refusal) while server repeats
            # EDS(0, 0, 1536, 1152)+Raw -> single 1536x1152 offer, rollback to 800x600 at first deadline.
            for sup_fail in ("timeout", "refusal"):
                now[0] = 2000.0
                mux_q, uc3_q = [], []
                s = rr.RfbSession(
                    channel_id=1, epoch=1, session_id=1, generation=1, app_id="geany",
                    width=512, height=384, pixel_depth=32,
                    send_mux=lambda c, e, f, p=b"", q=mux_q: q.append((c, e, f, p)),
                    send_uc3=lambda d, q=uc3_q: q.append(d),
                )
                s.on_mux_ready()
                s.on_mux_data(rr.RFB_VERSION_38 + b"\x01\x01\x00\x00\x00\x00")
                s.on_mux_data(struct.pack(">HH16sI", 512, 384, b"\x00" * 16, 0))
                s.on_mux_data(_eds_plus_raw(0, 0, 512, 384, b"\x10\x20\x30\xff"))
                s.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", s.revision))
                s.on_uc3_message(rr.UC3H_FOCUS, 0, b"\x01")
                s.on_mux_data(_eds_plus_raw(0, 0, 1536, 1152, b"\x22\x33\x44\xff"))
                s.on_uc3_message(rr.UC3H_RESIZE, 4, struct.pack(">HHBB", 800, 600, 32, 0))

                uc3_q.clear()
                mux_q.clear()
                if sup_fail == "timeout":
                    now[0] = s.inflight_resize[3] + 0.05
                    s.check_timeouts(now[0])
                else:
                    s.on_mux_data(_eds_plus_raw(1, 4, 1536, 1152, b"\x22\x33\x44\xff"))
                first_deadline = s.recovery_guest_deadline
                self.assertEqual(s.recovery_wait_guest_size, (1536, 1152))

                non_inc_reqs = 0
                set_desktop_cmds = []
                while now[0] < first_deadline + 0.2:
                    msgs = _parse_rfb_client_msgs(
                        b"".join(p for _, _, f, p in mux_q if f == rr.UC3_MUX_DATA)
                    )
                    mux_q.clear()
                    responded = False
                    for m in msgs:
                        if m[0] == "SetDesktopSize":
                            set_desktop_cmds.append((m[1], m[2], now[0]))
                        elif m[0] == "FramebufferUpdateRequest" and m[1] == 0:
                            non_inc_reqs += 1
                            s.on_mux_data(_eds_plus_raw(0, 0, 1536, 1152, b"\x22\x33\x44\xff"))
                            responded = True
                    if s.recovery_wait_guest_size is not None:
                        self.assertEqual(s.recovery_guest_deadline, first_deadline)
                    if set_desktop_cmds:
                        break
                    if not responded:
                        now[0] += 0.1
                        s.check_timeouts(now[0])

                offers_1536 = [
                    d for d in uc3_q
                    if struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_RESIZED
                    and struct.unpack_from(">HHH", d, 8)[:2] == (1536, 1152)
                ]
                self.assertEqual(len(offers_1536), 1)
                self.assertLessEqual(non_inc_reqs, 1)
                self.assertEqual([(w, h) for w, h, _ in set_desktop_cmds], [(800, 600)])
                uc3_q.clear()
                s.on_mux_data(_eds_plus_raw(1, 0, 800, 600, b"\x55\x66\x77\xff"))
                self.assertTrue(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_FRAME for d in uc3_q))
                s.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", s.revision))
                self.assertFalse(s.recovery_active)
                s.release_resources()

            # Part 3: Late old EDS(0, 0, 844, 619)+Raw arriving while rollback SetDesktopSize(512, 384)
            # is in flight must not overwrite desired_size or trigger SetDesktopSize(844, 619) / re-offer.
            for late_branch in ("restore_accept_after_late_eds", "refusal_then_restore"):
                now[0] = 3000.0
                mux_q, uc3_q = [], []
                s = rr.RfbSession(
                    channel_id=1, epoch=1, session_id=1, generation=1, app_id="firefox",
                    width=512, height=384, pixel_depth=32,
                    send_mux=lambda c, e, f, p=b"", q=mux_q: q.append((c, e, f, p)),
                    send_uc3=lambda d, q=uc3_q: q.append(d),
                )
                s.on_mux_ready()
                s.on_mux_data(rr.RFB_VERSION_38 + b"\x01\x01\x00\x00\x00\x00")
                s.on_mux_data(struct.pack(">HH16sI", 512, 384, b"\x00" * 16, 0))
                s.on_mux_data(_eds_plus_raw(0, 0, 512, 384, b"\x10\x20\x30\xff"))
                s.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", s.revision))
                s.on_uc3_message(rr.UC3H_FOCUS, 0, b"\x01")
                s.on_mux_data(_eds_plus_raw(0, 0, 844, 619, b"\x11\x22\x33\xff"))
                now[0] = s.recovery_guest_deadline + 0.05
                mux_q.clear()
                uc3_q.clear()
                s.check_timeouts(now[0])
                self.assertEqual(s.recovery_restore_target, (512, 384))
                self.assertEqual(s.desired_size, (512, 384))

                # Inject stale 844x619 EDS+Raw while SetDesktopSize(512, 384) is still in flight.
                mux_q.clear()
                uc3_q.clear()
                s.on_mux_data(_eds_plus_raw(0, 0, 844, 619, b"\xaa\xbb\xcc\xff"))
                self.assertEqual(s.desired_size, (512, 384))
                self.assertEqual((s.fb_w, s.fb_h), (512, 384))
                self.assertEqual(s.over_budget_server_size, (844, 619))
                self.assertFalse(any(struct.unpack_from(">HHI", d, 0)[0] in (rr.UC3H_RESIZED, rr.UC3H_FRAME) for d in uc3_q))

                if late_branch == "restore_accept_after_late_eds":
                    s.on_mux_data(_ext_eds(1, 0, 512, 384))
                    s.on_mux_data(_fbu_raw(512, 384, b"\x44\x55\x66\xff"))
                else:
                    s.on_mux_data(_ext_eds(1, 4, 844, 619))
                    self.assertFalse(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_RESIZED for d in uc3_q))
                    now[0] = s.over_budget_retry_at + 0.05
                    s.check_timeouts(now[0])
                    msgs = _parse_rfb_client_msgs(
                        b"".join(p for _, _, f, p in mux_q if f == rr.UC3_MUX_DATA)
                    )
                    sds = [(m[1], m[2]) for m in msgs if m[0] == "SetDesktopSize"]
                    self.assertEqual(sds, [(512, 384)])
                    s.on_mux_data(_ext_eds(1, 0, 512, 384))
                    s.on_mux_data(_fbu_raw(512, 384, b"\x44\x55\x66\xff"))

                sent_sds = [
                    (m[1], m[2])
                    for m in _parse_rfb_client_msgs(
                        b"".join(p for _, _, f, p in mux_q if f == rr.UC3_MUX_DATA)
                    )
                    if m[0] == "SetDesktopSize"
                ]
                self.assertFalse(any(sz == (844, 619) for sz in sent_sds))
                self.assertTrue(any(struct.unpack_from(">HHI", d, 0)[0] == rr.UC3H_FRAME for d in uc3_q))
                s.on_uc3_message(rr.UC3H_PRESENT, 0, struct.pack(">I", s.revision))
                self.assertFalse(s.recovery_active)
                self.assertIsNone(s.recovery_restore_target)
                mux_q.clear()
                s.on_uc3_message(rr.UC3H_INPUT, 0, struct.pack(">BBBBHBB", rr.UC3_INPUT_KEY_DOWN, 0, 0, 0, 0x0000, ord("z"), 0))
                self.assertTrue(any(f == rr.UC3_MUX_DATA and p[:1] == bytes([rr.RFB_C2S_KEY_EVENT]) for _, _, f, p in mux_q))
                s.release_resources()


if __name__ == "__main__":
    unittest.main()
