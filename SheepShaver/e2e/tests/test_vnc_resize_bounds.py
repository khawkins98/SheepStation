"""Offline actual-protocol tests for VNC desktop resize bounds (#2819).

Exercises production Vnc -> ThreadedVNCClientProxy -> factory/client ->
inherited RFBClient wire framing over an in-memory Twisted StringTransport.
No sockets, live guests, or monkeypatched pixels are used.
"""
from __future__ import annotations

from functools import lru_cache
from pathlib import Path
import struct

from PIL import Image
import pytest
from twisted.internet.testing import StringTransport
from vncdotool import api, rfb

from sse2e import vnc as vnc_module


def _server_init_bytes(width: int, height: int, name: bytes = b"test") -> bytes:
    """Serialize an RFB ServerInit message with 32-bit RGBX little-endian pixels."""
    pixel_format = struct.pack(
        "!BBBBHHHBBBxxx",
        32, 24, 0, 1,
        255, 255, 255,
        0, 8, 16,
    )
    return struct.pack("!HH16sI", width, height, pixel_format, len(name)) + name


def _desktop_size_update(width: int, height: int) -> bytes:
    """Serialize an RFB FramebufferUpdate carrying only DesktopSize."""
    return struct.pack(
        "!BxHHHHHi",
        rfb.MsgS2C.FRAMEBUFFER_UPDATE,
        1,
        0, 0, width, height,
        rfb.Encoding.PSEUDO_DESKTOP_SIZE,
    )


def _raw_rect_bytes(x: int, y: int, width: int, height: int, rgbx: bytes) -> bytes:
    assert len(rgbx) == width * height * 4
    return struct.pack(
        "!HHHHi",
        x, y, width, height,
        rfb.Encoding.RAW,
    ) + rgbx


def _framebuffer_update(*rects: bytes) -> bytes:
    return struct.pack("!BxH", rfb.MsgS2C.FRAMEBUFFER_UPDATE, len(rects)) + b"".join(rects)


def _make_solid_rgbx(width: int, height: int, color: tuple[int, int, int]) -> bytes:
    r, g, b = color
    pixel = bytes((r, g, b, 0))
    return pixel * (width * height)


def _make_banded_rgbx(width: int, height: int, split_x: int, split_y: int) -> bytes:
    """Distinct non-black colors in inner, outer-right, outer-bottom, and corner regions."""
    inner = bytes((10, 20, 30, 0))
    outer_right = bytes((200, 40, 80, 0))
    outer_bottom = bytes((40, 180, 90, 0))
    outer_corner = bytes((220, 210, 50, 0))
    top_row = inner * split_x + outer_right * (width - split_x)
    bot_row = outer_bottom * split_x + outer_corner * (width - split_x)
    return top_row * split_y + bot_row * (height - split_y)


def _crop_rgbx(full: bytes, full_w: int, x: int, y: int, w: int, h: int) -> bytes:
    row_bytes = w * 4
    if x == 0 and w == full_w:
        # Full rows are contiguous in the wire fixture, including tiled strips.
        return full[y * row_bytes:(y + h) * row_bytes]
    out = bytearray(w * h * 4)
    for row in range(h):
        src_off = ((y + row) * full_w + x) * 4
        dst_off = row * row_bytes
        out[dst_off:dst_off + row_bytes] = full[src_off:src_off + row_bytes]
    return bytes(out)


def _rgbx_to_rgb(rgbx: bytes) -> bytes:
    out = bytearray((len(rgbx) // 4) * 3)
    out[0::3] = rgbx[0::4]
    out[1::3] = rgbx[1::4]
    out[2::3] = rgbx[2::4]
    return bytes(out)


@lru_cache(maxsize=3)
def _fixture_frame_digest(width: int, height: int, rgbx: bytes) -> int:
    # Reuse the peer's digest of identical immutable frames. Every capture
    # still hashes the pixels it actually decoded against this receipt.
    return vnc_module.frame_rgb_fnv1a64(width, height, _rgbx_to_rgb(rgbx))


def _write_server_receipt(
    receipt_dir: Path,
    run_nonce: str,
    capture_nonce: str,
    width: int,
    height: int,
    rgb_hash: int,
) -> Path:
    path = receipt_dir / f"frame-receipt-{run_nonce}-{capture_nonce}.txt"
    h = f"{rgb_hash:016x}"
    path.write_text(
        f"version=2 run_nonce={run_nonce} capture_nonce={capture_nonce} "
        f"request=1 result=-1 width={width} height={height} rgb_fnv1a64={h} "
        "refresh_generation=1 lifecycle_lookup=1 lifecycle_status=1 "
        "lifecycle_stage_mask=f lifecycle_stage_flags=1 "
        "lifecycle_stage_points=f,f,f,f copy_serial=1 copy_packet_seq=2 "
        "target_packet_seq=1 target_generation=1 src_offset=1000 "
        f"src_pitch_pixels={width} dst_offset=2000 dst_pitch_pixels={width} "
        f"bytes_per_pixel=4 copy_width={width} copy_height={height} "
        "post_copy_hash=1111 scanout_hash=1111 "
        "full_stage_seen_mask=1f full_stage_valid_mask=1f full_stage_flags=1 "
        f"full_stage_width={','.join([str(width)] * 5)} "
        f"full_stage_height={','.join([str(height)] * 5)} "
        f"full_stage_hash={','.join([h] * 5)}\n"
    )
    return path


class _WireRFBServer:
    """Minimal in-memory RFB peer that parses real client wire messages."""

    def __init__(self, width: int, height: int, *, receipt_dir: Path | None = None,
                 run_nonce: str | None = None):
        self.width = width
        self.height = height
        self.receipt_dir = receipt_dir
        self.run_nonce = run_nonce
        self.framebuffer = bytes(width * height * 4)
        self.new_fb_size_pending = False
        self.include_stale_pixels_with_desktop_size = False
        self.split_into_strips = False
        self.force_partial_rect: tuple[int, int, int, int] | None = None
        self.write_receipt_even_if_partial = False
        self.desktop_size_on_every_request: list[tuple[int, int]] | None = None
        self.on_cut_text = None
        self.protocol = None
        self.requests: list[tuple[int, int, int, int, int, int]] = []
        self.cut_texts: list[str] = []
        self.pending_capture_nonce: str | None = None
        self.bad_requests = 0
        self._rx = bytearray()
        self._draining = False
        self._handshake_done = False

    def attach(self, protocol) -> None:
        self.protocol = protocol
        server = self

        class _PeerTransport(StringTransport):
            def write(self, data: bytes) -> None:
                super().write(data)
                server._on_client_bytes(data)

        protocol.transport = _PeerTransport()
        protocol.connectionMade()
        # Complete RFB 3.8 no-auth handshake + ServerInit.
        protocol.dataReceived(b"RFB 003.008\n")
        protocol.dataReceived(struct.pack("!BB", 1, 1))
        protocol.dataReceived(struct.pack("!I", 0))
        protocol.dataReceived(_server_init_bytes(self.width, self.height))
        self._handshake_done = True
        self._rx.clear()
        protocol.transport.clear()

    def set_framebuffer(self, width: int, height: int, rgbx: bytes,
                        *, pending_desktop_size: bool = False) -> None:
        assert len(rgbx) == width * height * 4
        self.width = width
        self.height = height
        self.framebuffer = rgbx
        self.new_fb_size_pending = pending_desktop_size

    def send_desktop_size(self, width: int, height: int) -> None:
        self.width = width
        self.height = height
        if len(self.framebuffer) != width * height * 4:
            self.framebuffer = bytes(width * height * 4)
        self.new_fb_size_pending = False
        self.protocol.dataReceived(_desktop_size_update(width, height))

    def _on_client_bytes(self, data: bytes) -> None:
        if not self._handshake_done:
            return
        self._rx.extend(data)
        if self._draining:
            return
        self._draining = True
        try:
            self._drain()
        finally:
            self._draining = False

    def _drain(self) -> None:
        while self._rx:
            msg_type = self._rx[0]
            if msg_type == 0:  # SetPixelFormat
                if len(self._rx) < 20:
                    return
                del self._rx[:20]
            elif msg_type == 2:  # SetEncodings
                if len(self._rx) < 4:
                    return
                count = struct.unpack("!xxH", self._rx[:4])[0]
                total = 4 + count * 4
                if len(self._rx) < total:
                    return
                del self._rx[:total]
            elif msg_type == 3:  # FramebufferUpdateRequest
                if len(self._rx) < 10:
                    return
                req = struct.unpack("!BBHHHH", self._rx[:10])
                del self._rx[:10]
                self.requests.append(req)
                self._handle_update_request(req)
            elif msg_type == 6:  # ClientCutText
                if len(self._rx) < 8:
                    return
                length = struct.unpack("!xxxxI", self._rx[:8])[0]
                total = 8 + length
                if len(self._rx) < total:
                    return
                text = bytes(self._rx[8:total]).decode("latin-1")
                del self._rx[:total]
                self.cut_texts.append(text)
                self._handle_cut_text(text)
            else:
                raise AssertionError(f"unexpected RFB C2S message type: {msg_type}")

    def _handle_cut_text(self, text: str) -> None:
        parts = text.split()
        if (len(parts) == 3 and parts[0] == "NS-FRAME-CAPTURE/1"
                and self.run_nonce is not None and parts[1] == self.run_nonce):
            self.pending_capture_nonce = parts[2]
            if self.on_cut_text is not None:
                self.on_cut_text(parts[2])

    def _handle_update_request(self, req: tuple[int, int, int, int, int, int]) -> None:
        _, incremental, x, y, w, h = req
        if self.desktop_size_on_every_request:
            idx = (len(self.requests) - 1) % len(self.desktop_size_on_every_request)
            next_w, next_h = self.desktop_size_on_every_request[idx]
            self.width, self.height = next_w, next_h
            self.framebuffer = bytes(next_w * next_h * 4)
            self.protocol.dataReceived(_desktop_size_update(next_w, next_h))
            return

        accepted_nonce = None
        if self.pending_capture_nonce is not None:
            # Mirror shared/SDL/vnc_server.cpp::vnc_frame_update_request().
            if (incremental or x != 0 or y != 0
                    or w != self.width or h != self.height):
                self.pending_capture_nonce = None
                self.bad_requests += 1
            else:
                accepted_nonce = self.pending_capture_nonce
                self.pending_capture_nonce = None

        if self.new_fb_size_pending:
            self.new_fb_size_pending = False
            rects = [struct.pack(
                "!HHHHi", 0, 0, self.width, self.height,
                rfb.Encoding.PSEUDO_DESKTOP_SIZE,
            )]
            if self.include_stale_pixels_with_desktop_size:
                cw = min(w, self.width - x)
                ch = min(h, self.height - y)
                if cw > 0 and ch > 0:
                    crop = _crop_rgbx(self.framebuffer, self.width, x, y, cw, ch)
                    rects.append(_raw_rect_bytes(x, y, cw, ch, crop))
            self.protocol.dataReceived(_framebuffer_update(*rects))
            return

        if self.force_partial_rect is not None:
            px, py, pw, ph = self.force_partial_rect
            crop = _crop_rgbx(self.framebuffer, self.width, px, py, pw, ph)
            self.protocol.dataReceived(
                _framebuffer_update(_raw_rect_bytes(px, py, pw, ph, crop)))
            if (self.write_receipt_even_if_partial
                    and accepted_nonce is not None
                    and self.receipt_dir is not None
                    and self.run_nonce is not None):
                digest = _fixture_frame_digest(self.width, self.height, self.framebuffer)
                _write_server_receipt(
                    self.receipt_dir, self.run_nonce, accepted_nonce,
                    self.width, self.height, digest,
                )
            return

        cw = min(w, max(0, self.width - x))
        ch = min(h, max(0, self.height - y))
        if cw == 0 or ch == 0:
            return
        if self.split_into_strips and ch > 1:
            top_h = ch // 2
            bot_h = ch - top_h
            r1 = _raw_rect_bytes(
                x, y, cw, top_h,
                _crop_rgbx(self.framebuffer, self.width, x, y, cw, top_h),
            )
            r2 = _raw_rect_bytes(
                x, y + top_h, cw, bot_h,
                _crop_rgbx(self.framebuffer, self.width, x, y + top_h, cw, bot_h),
            )
            self.protocol.dataReceived(_framebuffer_update(r1, r2))
        else:
            crop = _crop_rgbx(self.framebuffer, self.width, x, y, cw, ch)
            self.protocol.dataReceived(
                _framebuffer_update(_raw_rect_bytes(x, y, cw, ch, crop)))

        if (accepted_nonce is not None
                and self.receipt_dir is not None
                and self.run_nonce is not None):
            digest = _fixture_frame_digest(self.width, self.height, self.framebuffer)
            _write_server_receipt(
                self.receipt_dir, self.run_nonce, accepted_nonce,
                self.width, self.height, digest,
            )


def _connect_offline(monkeypatch, server: _WireRFBServer, *,
                     frame_receipt_dir: Path | None = None,
                     frame_run_nonce: str | None = None):
    monkeypatch.setattr(api.reactor, "running", True)
    monkeypatch.setattr(api.reactor, "callWhenRunning", lambda fn, *a: fn(*a))
    monkeypatch.setattr(api.reactor, "callFromThread", lambda fn, *a: fn(*a))
    monkeypatch.setattr(vnc_module, "FRAME_RECEIPT_TIMEOUT", 0.2)
    connected = []

    def offline_connect(factory, host, port, family):
        protocol = factory.buildProtocol(None)
        server.attach(protocol)
        connected.append(protocol)

    monkeypatch.setattr(api, "factory_connect", offline_connect)
    kwargs = {}
    if frame_receipt_dir is not None:
        kwargs["frame_receipt_dir"] = frame_receipt_dir
        kwargs["frame_run_nonce"] = frame_run_nonce
    vnc = vnc_module.Vnc(**kwargs)
    assert len(connected) == 1
    return vnc, connected[0]


@pytest.mark.parametrize("joined", [False, True], ids=["default", "frame-receipt"])
def test_wire_framebuffer_update_request_tracks_desktop_size_enlargement_and_shrink(
    monkeypatch, tmp_path, joined
):
    server = _WireRFBServer(1152, 900)
    opts = (
        {"frame_receipt_dir": tmp_path, "frame_run_nonce": "0123456789abcdef"}
        if joined else {}
    )
    vnc, protocol = _connect_offline(monkeypatch, server, **opts)

    # Baseline 1152x900 full-frame request on the wire.
    protocol.transport.clear()
    protocol.framebufferUpdateRequest(incremental=False)
    assert struct.unpack("!BBHHHH", protocol.transport.value()) == (3, 0, 0, 0, 1152, 900)

    # Enlargement: 1152x900 -> 1680x1050 via actual DesktopSize pseudo-encoding.
    server.send_desktop_size(1680, 1050)
    assert protocol.screen.size == (1680, 1050)
    assert (protocol.width, protocol.height) == (1680, 1050)
    protocol.transport.clear()
    protocol.framebufferUpdateRequest(incremental=False)
    assert struct.unpack("!BBHHHH", protocol.transport.value()) == (3, 0, 0, 0, 1680, 1050)

    # Pointer scaling also observes the updated canvas bounds.
    vnc.set_guest_geometry(800, 600)
    assert vnc.canvas_point(799, 599) == (1679, 1049)

    # Shrink: 1680x1050 -> 800x600 via actual DesktopSize pseudo-encoding.
    server.send_desktop_size(800, 600)
    assert protocol.screen.size == (800, 600)
    assert (protocol.width, protocol.height) == (800, 600)
    protocol.transport.clear()
    protocol.framebufferUpdateRequest(incremental=False)
    assert struct.unpack("!BBHHHH", protocol.transport.value()) == (3, 0, 0, 0, 800, 600)
    assert vnc.canvas_point(799, 599) == (799, 599)


@pytest.mark.parametrize("joined", [False, True], ids=["default", "frame-receipt"])
def test_first_capture_after_enlargement_requests_full_bounds_and_populates_outer_pixels(
    monkeypatch, tmp_path, joined
):
    server = _WireRFBServer(1152, 900)
    opts = (
        {"frame_receipt_dir": tmp_path, "frame_run_nonce": "0123456789abcdef"}
        if joined else {}
    )
    vnc, _ = _connect_offline(monkeypatch, server, **opts)

    enlarged = _make_banded_rgbx(1680, 1050, 1152, 900)
    server.set_framebuffer(1680, 1050, enlarged, pending_desktop_size=False)
    server.send_desktop_size(1680, 1050)

    out_png = tmp_path / "enlarged.png"
    vnc.capture(str(out_png))

    assert server.requests == [(3, 0, 0, 0, 1680, 1050)]
    with Image.open(out_png) as img:
        assert img.size == (1680, 1050)
        assert img.getpixel((100, 100)) == (10, 20, 30)
        assert img.getpixel((1600, 100)) == (200, 40, 80)
        assert img.getpixel((100, 1000)) == (40, 180, 90)
        assert img.getpixel((1679, 1049)) == (220, 210, 50)


@pytest.mark.parametrize("with_stale_pixels", [False, True],
                         ids=["desktop-size-only", "desktop-size-plus-stale-rect"])
def test_capture_during_pending_desktop_size_rerequests_full_new_dimensions(
    monkeypatch, tmp_path, with_stale_pixels
):
    server = _WireRFBServer(1152, 900)
    server.include_stale_pixels_with_desktop_size = with_stale_pixels
    vnc, _ = _connect_offline(monkeypatch, server)

    # Server resized in place (LibVNCServer newFBSizePending=TRUE) before client knows.
    enlarged = _make_banded_rgbx(1680, 1050, 1152, 900)
    server.set_framebuffer(1680, 1050, enlarged, pending_desktop_size=True)

    out_png = tmp_path / "after_pending_resize.png"
    vnc.capture(str(out_png))

    # First wire request uses pre-resize knowledge; upon receiving DesktopSize,
    # the client MUST NOT save black padding and MUST re-request 1680x1050.
    assert server.requests == [
        (3, 0, 0, 0, 1152, 900),
        (3, 0, 0, 0, 1680, 1050),
    ]
    with Image.open(out_png) as img:
        assert img.size == (1680, 1050)
        assert img.getpixel((100, 100)) == (10, 20, 30)
        assert img.getpixel((1600, 100)) == (200, 40, 80)
        assert img.getpixel((100, 1000)) == (40, 180, 90)
        assert img.getpixel((1679, 1049)) == (220, 210, 50)


@pytest.mark.parametrize("pending_resize,strips", [
    (False, False),
    (True, False),
    (False, True),
], ids=["post-desktop-size", "mid-capture-desktop-size", "tiled-strips"])
def test_joined_capture_succeeds_after_resize(
    monkeypatch, tmp_path, pending_resize, strips
):
    run_nonce = "0123456789abcdef"
    receipt_dir = tmp_path / "receipts"
    receipt_dir.mkdir()
    server = _WireRFBServer(1152, 900, receipt_dir=receipt_dir, run_nonce=run_nonce)
    server.split_into_strips = strips
    vnc, _ = _connect_offline(
        monkeypatch, server,
        frame_receipt_dir=receipt_dir,
        frame_run_nonce=run_nonce,
    )

    enlarged = _make_banded_rgbx(1680, 1050, 1152, 900)
    server.set_framebuffer(1680, 1050, enlarged, pending_desktop_size=pending_resize)
    if not pending_resize:
        server.send_desktop_size(1680, 1050)

    out_png = tmp_path / "joined.png"
    fields = vnc.capture_joined(str(out_png))

    assert (int(fields["width"]), int(fields["height"])) == (1680, 1050)
    assert server.requests[-1] == (3, 0, 0, 0, 1680, 1050)
    assert (tmp_path / "joined.png.frame-receipt.txt").is_file()
    with Image.open(out_png) as img:
        assert img.size == (1680, 1050)
        assert img.getpixel((1679, 1049)) == (220, 210, 50)


def test_joined_capture_fail_closed_when_frame_does_not_cover_new_dimensions(
    monkeypatch, tmp_path
):
    """A correctly sized all-black PIL Image alone must NOT pass as a complete frame."""
    run_nonce = "0123456789abcdef"
    receipt_dir = tmp_path / "receipts"
    receipt_dir.mkdir()
    server = _WireRFBServer(1152, 900, receipt_dir=receipt_dir, run_nonce=run_nonce)
    vnc, _ = _connect_offline(
        monkeypatch, server,
        frame_receipt_dir=receipt_dir,
        frame_run_nonce=run_nonce,
    )

    # All-black 1680x1050 framebuffer: a black-padded PIL Image created by
    # updateDesktopSize() has the exact same size AND exact same FNV-1a hash!
    black_enlarged = bytes(1680 * 1050 * 4)
    server.set_framebuffer(1680, 1050, black_enlarged, pending_desktop_size=False)
    server.send_desktop_size(1680, 1050)
    # Deliver only the old 1152x900 rectangle while still emitting a matching
    # 1680x1050 all-black receipt.
    server.force_partial_rect = (0, 0, 1152, 900)
    server.write_receipt_even_if_partial = True

    out_png = tmp_path / "partial_black.png"
    with pytest.raises(RuntimeError, match="complete frame|coverage"):
        vnc.capture_joined(str(out_png))

    assert not (tmp_path / "partial_black.png.frame-receipt.txt").exists()


def test_joined_capture_fail_closed_without_resize_aware_coverage_proof(
    monkeypatch, tmp_path
):
    """A resized PIL Image saved without protocol coverage proof must be rejected."""
    run_nonce = "0123456789abcdef"
    receipt_dir = tmp_path / "receipts"
    receipt_dir.mkdir()
    out_png = tmp_path / "unproven.png"

    class _BypassedClient:
        def __init__(self):
            self.protocol = type("P", (), {"width": 1680, "height": 1050})()
            self.capture_nonce = None

        def paste(self, text: str) -> None:
            self.capture_nonce = text.split()[2]

        def captureScreen(self, path: str, incremental: bool = False) -> None:
            img = Image.new("RGB", (1680, 1050), "black")
            img.save(path)
            digest = vnc_module.frame_rgb_fnv1a64(1680, 1050, img.tobytes())
            _write_server_receipt(
                receipt_dir, run_nonce, self.capture_nonce, 1680, 1050, digest,
            )

    monkeypatch.setattr(vnc_module.api, "connect", lambda *a, **k: _BypassedClient())
    vnc = vnc_module.Vnc(frame_receipt_dir=receipt_dir, frame_run_nonce=run_nonce)

    with pytest.raises(RuntimeError, match="coverage proof"):
        vnc.capture_joined(str(out_png))
    assert not (tmp_path / "unproven.png.frame-receipt.txt").exists()


def test_capture_after_shrink_requests_smaller_bounds(monkeypatch, tmp_path):
    server = _WireRFBServer(1680, 1050)
    vnc, _ = _connect_offline(monkeypatch, server)

    shrunk = _make_solid_rgbx(800, 600, (30, 120, 210))
    server.set_framebuffer(800, 600, shrunk, pending_desktop_size=True)

    out_png = tmp_path / "shrunk.png"
    vnc.capture(str(out_png))

    assert server.requests == [
        (3, 0, 0, 0, 1680, 1050),
        (3, 0, 0, 0, 800, 600),
    ]
    with Image.open(out_png) as img:
        assert img.size == (800, 600)
        assert img.getpixel((799, 599)) == (30, 120, 210)


@pytest.mark.parametrize("rects,size,expected", [
    ([(0, 0, 1680, 1050)], (1680, 1050), True),
    ([(0, 0, 1680, 900), (0, 900, 1680, 150)], (1680, 1050), True),
    ([(0, 0, 1152, 900), (1152, 0, 528, 900),
      (0, 900, 1152, 150), (1152, 900, 528, 150)], (1680, 1050), True),
    ([(0, 0, 1152, 900)], (1680, 1050), False),
    ([(0, 0, 1152, 900), (1152, 0, 528, 900),
      (0, 900, 1152, 150)], (1680, 1050), False),
    ([], (1680, 1050), False),
    ([(0, 0, 1680, 1050)], (0, 0), False),
])
def test_rects_cover_bounds_exact_2d_coverage(rects, size, expected):
    assert vnc_module._rects_cover_bounds(rects, size[0], size[1]) is expected


def test_oscillating_desktop_size_caps_rerequests_and_clears_deferred(
    monkeypatch, tmp_path
):
    server = _WireRFBServer(1152, 900)
    server.desktop_size_on_every_request = [(1680, 1050), (1280, 800)]
    vnc, protocol = _connect_offline(monkeypatch, server)

    out_png = tmp_path / "oscillating.png"
    with pytest.raises(RuntimeError, match="kept resizing"):
        vnc.capture(str(out_png))

    assert protocol.deferred is None
    assert len(server.requests) == 1 + vnc_module.MAX_RESIZE_REREQUESTS
    assert not out_png.exists()

    # Further DesktopSize updates after errback must NOT trigger new wire requests.
    prior_requests = len(server.requests)
    server.send_desktop_size(1024, 768)
    assert len(server.requests) == prior_requests
    assert protocol.deferred is None


@pytest.mark.parametrize("mid_capture", [True, False],
                         ids=["mid-capture", "pre-capture"])
def test_zero_dimension_desktop_size_fails_closed_without_zero_request(
    monkeypatch, tmp_path, mid_capture
):
    server = _WireRFBServer(1152, 900)
    vnc, protocol = _connect_offline(monkeypatch, server)

    if mid_capture:
        server.desktop_size_on_every_request = [(0, 0)]
    else:
        server.send_desktop_size(0, 0)

    out_png = tmp_path / "zero.png"
    with pytest.raises(RuntimeError, match="invalid dimensions 0x0"):
        vnc.capture(str(out_png))

    assert protocol.deferred is None
    assert (3, 0, 0, 0, 0, 0) not in server.requests
    expected_reqs = [(3, 0, 0, 0, 1152, 900)] if mid_capture else []
    assert server.requests == expected_reqs
    assert not out_png.exists()


@pytest.mark.parametrize("pending_resize,with_clipped_stale_rect", [
    (False, False),
    (True, False),
    (True, True),
], ids=["post-desktop-size", "mid-capture-desktop-size", "mid-capture-clipped-rect"])
def test_joined_capture_succeeds_after_shrink(
    monkeypatch, tmp_path, pending_resize, with_clipped_stale_rect
):
    run_nonce = "0123456789abcdef"
    receipt_dir = tmp_path / "receipts"
    receipt_dir.mkdir()
    server = _WireRFBServer(1680, 1050, receipt_dir=receipt_dir, run_nonce=run_nonce)
    server.include_stale_pixels_with_desktop_size = with_clipped_stale_rect
    vnc, _ = _connect_offline(
        monkeypatch, server,
        frame_receipt_dir=receipt_dir,
        frame_run_nonce=run_nonce,
    )

    shrunk = _make_solid_rgbx(800, 600, (30, 120, 210))
    server.set_framebuffer(800, 600, shrunk, pending_desktop_size=pending_resize)
    if not pending_resize:
        server.send_desktop_size(800, 600)

    out_png = tmp_path / "joined_shrunk.png"
    fields = vnc.capture_joined(str(out_png))

    assert (int(fields["width"]), int(fields["height"])) == (800, 600)
    assert server.requests[-1] == (3, 0, 0, 0, 800, 600)
    assert (tmp_path / "joined_shrunk.png.frame-receipt.txt").is_file()
    with Image.open(out_png) as img:
        assert img.size == (800, 600)
        assert img.getpixel((799, 599)) == (30, 120, 210)


def test_joined_capture_fail_closed_when_resize_retries_exhausted(
    monkeypatch, tmp_path
):
    run_nonce = "0123456789abcdef"
    receipt_dir = tmp_path / "receipts"
    receipt_dir.mkdir()
    server = _WireRFBServer(1152, 900, receipt_dir=receipt_dir, run_nonce=run_nonce)
    sizes = [(1280, 800), (1440, 900), (1680, 1050), (800, 600)]
    step = {"i": 0}

    def arm_next_resize(_nonce: str) -> None:
        w, h = sizes[step["i"] % len(sizes)]
        step["i"] += 1
        server.set_framebuffer(w, h, _make_solid_rgbx(w, h, (10, 20, 30)),
                               pending_desktop_size=True)

    server.on_cut_text = arm_next_resize
    vnc, protocol = _connect_offline(
        monkeypatch, server,
        frame_receipt_dir=receipt_dir,
        frame_run_nonce=run_nonce,
    )

    out_png = tmp_path / "exhausted.png"
    with pytest.raises(RuntimeError, match="kept resizing"):
        vnc.capture_joined(str(out_png))

    assert protocol.deferred is None
    assert len(server.cut_texts) == 1 + vnc_module.MAX_JOINED_RESIZE_RETRIES
    nonces = [text.split()[2] for text in server.cut_texts]
    assert len(set(nonces)) == len(nonces)
    assert not (tmp_path / "exhausted.png.frame-receipt.txt").exists()
