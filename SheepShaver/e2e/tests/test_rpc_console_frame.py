"""Offline tests for sse2e RPC + SHM console frame backend and RpcConsole (#3815)."""
from __future__ import annotations

import json
import os
import socket
import stat
import struct
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path
from types import SimpleNamespace

import pytest
from PIL import Image

from sse2e import driver as driver_mod, rpc, session as session_mod, uidump, vnc as vnc_mod
from sse2e.console_frame import (
    CONSOLE_FRAME_HEADER_STRUCT,
    CONSOLE_FRAME_MAX_DIMENSION,
    CONSOLE_FRAME_MAX_PIXELS,
    CONSOLE_FRAME_VERSION,
    ConsoleFrameClient,
    ConsoleFrameError,
    ConsoleSessionBinding,
    HeldMenuCleanupError,
    RpcConsole,
    StaleConsoleSessionError,
    map_region_to_canvas,
    resolve_mac_key_chord,
)


E2E_DIR = Path(__file__).resolve().parents[1]
GESTURE_CONTRACT_PATH = Path(__file__).resolve().parent / "fixtures" / "console-gesture-contract-v1.json"


def _open_fd_snapshot() -> set[tuple[int, int, int]]:
    """Return ``(fd, device, inode)`` for every descriptor open in this process."""
    fd_dir = Path("/dev/fd") if Path("/dev/fd").is_dir() else Path("/proc/self/fd")
    snapshot = set()
    for name in os.listdir(fd_dir):
        try:
            info = os.fstat(int(name))
        except OSError:
            continue  # Closed since the listing, such as the listing's own descriptor.
        snapshot.add((int(name), info.st_dev, info.st_ino))
    return snapshot


def _assert_no_new_fds(baseline: set[tuple[int, int, int]]) -> None:
    """Fail on descriptors opened since ``baseline`` and still open.

    Descriptors that disappeared are not a leak: the snapshot covers the whole
    process, so leftovers of an earlier test may be closed while this one runs.
    The device and inode keep a leak visible if it reuses such a freed number.
    """
    leaked = _open_fd_snapshot() - baseline
    assert not leaked, f"descriptors left open: {sorted(leaked)}"


def _make_readonly_shm_or_file(tmp_path: Path, payload: bytes, name_tag: str) -> int:
    """Create a read-only FD backed by POSIX shm_open (when available) or a temp file."""
    try:
        import _posixshmem
        from multiprocessing import shared_memory

        shm = shared_memory.SharedMemory(create=True, size=len(payload))
        try:
            shm.buf[: len(payload)] = payload
            ro_fd = _posixshmem.shm_open(f"/{shm.name}", os.O_RDONLY, 0)
            return ro_fd
        finally:
            try:
                shm.unlink()
            finally:
                shm.close()
    except Exception:
        path = tmp_path / f"{name_tag}.bin"
        path.write_bytes(payload)
        return os.open(path, os.O_RDONLY)


def _send_frame_over_unix(
    sock_path: Path,
    header_fields: tuple[int, int, int, int, int, int, int, int],
    fds: list[int],
) -> None:
    header_bytes = CONSOLE_FRAME_HEADER_STRUCT.pack(*header_fields)
    client = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    client.settimeout(3.0)
    try:
        client.connect(str(sock_path))
        ancdata = (
            [(socket.SOL_SOCKET, socket.SCM_RIGHTS, struct.pack(f"{len(fds)}i", *fds))]
            if fds
            else []
        )
        client.sendmsg([header_bytes], ancdata)
        # Keep the sender socket open briefly so Darwin LOCAL_PEERPID remains readable
        # while the receiver inspects peer credentials (matches rpc_server.cpp).
        client.settimeout(0.5)
        try:
            client.recv(1)
        except OSError:
            pass
    finally:
        client.close()


def _bgra_test_image(width: int, height: int, stride: int | None = None) -> tuple[bytes, bytes]:
    """Return (bgra_bytes, expected_rgb_bytes) for deterministic pixel testing."""
    row_bytes = width * 4
    actual_stride = row_bytes if stride is None else stride
    assert actual_stride >= row_bytes
    bgra = bytearray(actual_stride * height)
    rgb = bytearray(width * height * 3)
    for y in range(height):
        for x in range(width):
            b = (x * 53 + y * 17) & 0xFF
            g = (x * 29 + y * 61) & 0xFF
            r = (x * 97 + y * 31) & 0xFF
            a = (x + y) & 0xFF
            off = y * actual_stride + x * 4
            bgra[off : off + 4] = bytes((b, g, r, a))
            rgb_off = (y * width + x) * 3
            rgb[rgb_off : rgb_off + 3] = bytes((r, g, b))
    return bytes(bgra), bytes(rgb)


def _recv_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError("peer closed")
        buf.extend(chunk)
    return bytes(buf)


def _read_rpc_header_and_args(sock: socket.socket) -> tuple[int, list[tuple[int, int | str]]]:
    start, method = struct.unpack("!2i", _recv_exact(sock, 8))
    assert start == rpc.RPC_MESSAGE_START
    args: list[tuple[int, int | str]] = []
    while True:
        tag = struct.unpack("!i", _recv_exact(sock, 4))[0]
        if tag == rpc.RPC_MESSAGE_END:
            return method, args
        if tag == rpc.RPC_TYPE_INT32:
            val = struct.unpack("!i", _recv_exact(sock, 4))[0]
            args.append((tag, val))
        elif tag == rpc.RPC_TYPE_UINT32:
            val = struct.unpack("!I", _recv_exact(sock, 4))[0]
            args.append((tag, val))
        elif tag == rpc.RPC_TYPE_STRING:
            length = struct.unpack("!i", _recv_exact(sock, 4))[0]
            text = _recv_exact(sock, length).decode("utf-8")
            args.append((tag, text))
        else:
            raise AssertionError(f"unexpected tag {tag}")


def test_rpc_constants_match_rpc_h():
    assert rpc.RPC_TYPE_UINT32 == -2003
    assert rpc.METHOD_MOUSE_MOTION_REL == 38
    assert rpc.METHOD_MOUSE_REL_MODE == 39
    assert rpc.METHOD_INPUT_CURSOR_POINT == 41
    assert rpc.METHOD_CONSOLE_FRAME == 46
    assert rpc.METHOD_GET_WINDOW_FRAME == 51
    assert rpc.METHOD_SET_WINDOW_FRAME == 52
    assert rpc.METHOD_SET_FULLSCREEN == 53
    assert rpc.METHOD_INPUT_POINTER == 56
    assert rpc.METHOD_INPUT_BUTTON == 57
    assert rpc.METHOD_INPUT_KEY == 58


def test_rpc_client_console_and_window_methods():
    client_sock, server_sock = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
    observed: list[tuple[int, list[tuple[int, int | str]]]] = []

    def server() -> None:
        try:
            for _ in range(10):
                method, args = _read_rpc_header_and_args(server_sock)
                observed.append((method, args))
                if method == rpc.METHOD_CONSOLE_FRAME:
                    server_sock.sendall(
                        struct.pack(
                            "!5i",
                            rpc.RPC_MESSAGE_REPLY,
                            rpc.RPC_TYPE_INT32,
                            1,
                            rpc.RPC_MESSAGE_END,
                            rpc.RPC_MESSAGE_ACK,
                        )
                    )
                elif method in (
                    rpc.METHOD_MOUSE_MOTION_REL,
                    rpc.METHOD_MOUSE_REL_MODE,
                    rpc.METHOD_SET_WINDOW_FRAME,
                    rpc.METHOD_SET_FULLSCREEN,
                    rpc.METHOD_INPUT_POINTER,
                    rpc.METHOD_INPUT_BUTTON,
                    rpc.METHOD_INPUT_KEY,
                ):
                    server_sock.sendall(struct.pack("!i", rpc.RPC_MESSAGE_ACK))
                elif method == rpc.METHOD_INPUT_CURSOR_POINT:
                    payload = b"320,-12" if len(observed) == 3 else b"unreadable"
                    server_sock.sendall(
                        struct.pack("!3i", rpc.RPC_MESSAGE_REPLY, rpc.RPC_TYPE_STRING, len(payload))
                        + payload
                        + struct.pack("!2i", rpc.RPC_MESSAGE_END, rpc.RPC_MESSAGE_ACK)
                    )
                elif method == rpc.METHOD_GET_WINDOW_FRAME:
                    payload = json.dumps(
                        {
                            "x": 100,
                            "y": 50,
                            "width": 800,
                            "height": 600,
                            "position_valid": True,
                            "fullscreen": False,
                        }
                    ).encode("utf-8")
                    server_sock.sendall(
                        struct.pack("!3i", rpc.RPC_MESSAGE_REPLY, rpc.RPC_TYPE_STRING, len(payload))
                        + payload
                        + struct.pack("!2i", rpc.RPC_MESSAGE_END, rpc.RPC_MESSAGE_ACK)
                    )
        finally:
            server_sock.close()

    thread = threading.Thread(target=server)
    thread.start()
    try:
        with rpc.RpcClient(client_sock) as client:
            assert client.peer_pid() == os.getpid()
            assert client.invoke_console_frame(7, Path("/tmp/ss-frame/frame")) == 1
            client.mouse_motion_rel(-15, 25)
            assert client.cursor_point() == (320, -12)
            assert client.cursor_point() is None
            frame = client.get_window_frame()
            assert frame["width"] == 800 and frame["fullscreen"] is False
            client.set_window_frame(10, 20, 1024, 768, set_pos=True)
            client.set_fullscreen(None)
            client.input_pointer(320, 240)
            client.input_button(0, True)
            client.input_key(0x24, False)
            with pytest.raises(ValueError, match="set_fullscreen"):
                client.set_fullscreen(2)
            with pytest.raises(ValueError, match="input_pointer"):
                client.input_pointer(-1, 10)
            with pytest.raises(ValueError, match="input_button"):
                client.input_button(3, True)
            with pytest.raises(ValueError, match="input_key"):
                client.input_key(0x80, True)
    finally:
        thread.join(timeout=2.0)

    assert observed == [
        (rpc.METHOD_CONSOLE_FRAME, [(rpc.RPC_TYPE_UINT32, 7), (rpc.RPC_TYPE_STRING, "/tmp/ss-frame/frame")]),
        (rpc.METHOD_MOUSE_MOTION_REL, [(rpc.RPC_TYPE_INT32, -15), (rpc.RPC_TYPE_INT32, 25)]),
        (rpc.METHOD_INPUT_CURSOR_POINT, []),
        (rpc.METHOD_INPUT_CURSOR_POINT, []),
        (rpc.METHOD_GET_WINDOW_FRAME, []),
        (
            rpc.METHOD_SET_WINDOW_FRAME,
            [
                (rpc.RPC_TYPE_INT32, 10),
                (rpc.RPC_TYPE_INT32, 20),
                (rpc.RPC_TYPE_INT32, 1024),
                (rpc.RPC_TYPE_INT32, 768),
                (rpc.RPC_TYPE_INT32, 1),
            ],
        ),
        (rpc.METHOD_SET_FULLSCREEN, [(rpc.RPC_TYPE_INT32, -1)]),
        (rpc.METHOD_INPUT_POINTER, [(rpc.RPC_TYPE_INT32, 320), (rpc.RPC_TYPE_INT32, 240)]),
        (rpc.METHOD_INPUT_BUTTON, [(rpc.RPC_TYPE_INT32, 0), (rpc.RPC_TYPE_INT32, 1)]),
        (rpc.METHOD_INPUT_KEY, [(rpc.RPC_TYPE_INT32, 0x24), (rpc.RPC_TYPE_INT32, 0)]),
    ]


def test_console_frame_client_shm_bgra_to_png_hash_and_darwin_page_rounding(tmp_path):
    # Choose dimensions whose byte size (5 * 3 * 4 = 60 bytes) is not page-aligned,
    # exercising Darwin shm_open's page-rounded fstat size alongside BGRA8 -> RGB parity.
    width, height = 5, 3
    stride = width * 4
    bgra, expected_rgb = _bgra_test_image(width, height, stride=stride)
    expected_hash = vnc_mod.frame_rgb_fnv1a64(width, height, expected_rgb)

    with ConsoleFrameClient(expected_peer_pid=os.getpid(), timeout=2.0) as frame_client:
        assert stat.S_IMODE(os.stat(frame_client.directory).st_mode) == 0o700
        assert stat.S_IMODE(os.stat(frame_client.socket_path).st_mode) == 0o600
        sock_dir = frame_client.directory

        statuses = iter([0, 0, 1])  # Pending twice, then ready!
        sender_threads: list[threading.Thread] = []

        class FakeRpc:
            def invoke_console_frame(self, session: int, socket_path: Path) -> int:
                status = next(statuses)
                if status == 1:
                    fd = _make_readonly_shm_or_file(tmp_path, bgra, "frame-5x3")

                    def _send() -> None:
                        try:
                            _send_frame_over_unix(
                                socket_path,
                                (CONSOLE_FRAME_VERSION, session, 2, 9, width, height, stride, len(bgra)),
                                [fd],
                            )
                        finally:
                            os.close(fd)

                    t = threading.Thread(target=_send)
                    sender_threads.append(t)
                    t.start()
                return status

        out_png = tmp_path / "captured.png"
        snap = frame_client.capture(FakeRpc(), out_png, session=42)
        for t in sender_threads:
            t.join(timeout=2.0)

        assert snap.header.width == width
        assert snap.header.height == height
        assert snap.header.generation == 2
        assert snap.header.sequence == 9
        assert snap.frame_hash == expected_hash

        with Image.open(out_png) as decoded:
            rgb = decoded.convert("RGB")
            assert rgb.size == (width, height)
            assert rgb.tobytes() == expected_rgb
            assert vnc_mod.frame_rgb_fnv1a64(rgb.width, rgb.height, rgb.tobytes()) == expected_hash

    assert not sock_dir.exists()


@pytest.mark.skipif(sys.platform != "darwin", reason="Linux keeps SO_PEERCRED after a hangup")
@pytest.mark.parametrize("hangups", [1, None])
def test_a_sender_that_hung_up_first_is_asked_again_until_the_deadline(monkeypatch, tmp_path, hangups):
    """A busy host can delay accept() past the 750 ms the emulator waits before it hangs up."""
    bgra, _ = _bgra_test_image(2, 2)
    calls, threads = [], []

    class BusyHostRpc:
        def invoke_console_frame(self, session: int, socket_path: Path) -> int:
            calls.append(session)
            if hangups is None or len(calls) <= hangups:
                gone = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                gone.connect(str(socket_path))
                gone.close()
                time.sleep(0.01)
                return 1
            fd = _make_readonly_shm_or_file(tmp_path, bgra, "frame-2x2")
            header = (CONSOLE_FRAME_VERSION, session, 1, 7, 2, 2, 8, len(bgra))
            threads.append(threading.Thread(target=_send_frame_over_unix, args=(socket_path, header, [fd])))
            threads[-1].start()
            return 1

    monkeypatch.setattr(ConsoleFrameClient, "sender_gone_retries", 0)
    timeout = 2.0 if hangups else 0.2
    with ConsoleFrameClient(expected_peer_pid=os.getpid(), timeout=timeout) as frame_client:
        if hangups:
            assert frame_client.capture_frame(BusyHostRpc()).header.sequence == 7
            assert len(calls) == 2 and ConsoleFrameClient.sender_gone_retries == 1
        else:
            with pytest.raises((ConsoleFrameError, TimeoutError)):
                frame_client.capture_frame(BusyHostRpc())
            assert len(calls) > 2 and ConsoleFrameClient.sender_gone_retries >= len(calls) - 1
    for thread in threads:
        thread.join(timeout=2.0)


def test_console_frame_client_supports_padded_stride(tmp_path):
    width, height, stride = 4, 3, 32  # 16 pixel bytes + 16 pad bytes per row
    bgra, expected_rgb = _bgra_test_image(width, height, stride=stride)
    expected_hash = vnc_mod.frame_rgb_fnv1a64(width, height, expected_rgb)

    file_path = tmp_path / "padded.bgra"
    file_path.write_bytes(bgra)

    with ConsoleFrameClient(expected_peer_pid=os.getpid(), timeout=2.0) as frame_client:
        class FakeRpc:
            def invoke_console_frame(self, session: int, socket_path: Path) -> int:
                fd = os.open(file_path, os.O_RDONLY)

                def _send() -> None:
                    try:
                        _send_frame_over_unix(
                            socket_path,
                            (CONSOLE_FRAME_VERSION, session, 1, 1, width, height, stride, len(bgra)),
                            [fd],
                        )
                    finally:
                        os.close(fd)

                threading.Thread(target=_send, daemon=True).start()
                return 1

        out_png = tmp_path / "padded.png"
        snap = frame_client.capture(FakeRpc(), out_png, session=1)
        assert snap.frame_hash == expected_hash
        with Image.open(out_png) as img:
            assert img.convert("RGB").tobytes() == expected_rgb


@pytest.mark.parametrize(
    "bad_header,match",
    [
        ((2, 1, 1, 1, 2, 2, 8, 16), "version"),
        ((1, 0, 1, 1, 2, 2, 8, 16), "session"),
        ((1, 9, 1, 1, 2, 2, 8, 16), "session mismatch"),
        ((1, 1, 0, 1, 2, 2, 8, 16), "generation/sequence"),
        ((1, 1, 1, 0, 2, 2, 8, 16), "generation/sequence"),
        ((1, 1, 1, 1, 0, 2, 8, 16), "dimensions"),
        ((1, 1, 1, 1, CONSOLE_FRAME_MAX_DIMENSION + 1, 1, (CONSOLE_FRAME_MAX_DIMENSION + 1) * 4, (CONSOLE_FRAME_MAX_DIMENSION + 1) * 4), "dimensions"),
        ((1, 1, 1, 1, 4096, 2161, 4096 * 4, 4096 * 4 * 2161), "pixel count"),
        ((1, 1, 1, 1, 4, 2, 12, 24), "stride"),
        ((1, 1, 1, 1, 2, 2, 8, 12), "size"),
    ],
)
def test_console_frame_rejects_invalid_headers_and_closes_fds(tmp_path, bad_header, match):
    payload_path = tmp_path / "frame.bin"
    payload_path.write_bytes(b"\x00" * 16)

    with ConsoleFrameClient(expected_peer_pid=os.getpid(), timeout=1.0) as frame_client:
        baseline_fds = _open_fd_snapshot()
        recv_sock, send_sock = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
        fd = os.open(payload_path, os.O_RDONLY)
        try:
            send_sock.sendmsg(
                [CONSOLE_FRAME_HEADER_STRUCT.pack(*bad_header)],
                [(socket.SOL_SOCKET, socket.SCM_RIGHTS, struct.pack("i", fd))],
            )
            os.close(fd)
            fd = -1
            with pytest.raises(ConsoleFrameError, match=match):
                frame_client.receive_frame(recv_sock, expected_session=1)
        finally:
            if fd >= 0:
                os.close(fd)
            recv_sock.close()
            send_sock.close()
        _assert_no_new_fds(baseline_fds)


def test_console_frame_rejects_rw_fd_extra_fds_pipe_and_wrong_size(tmp_path):
    payload_path = tmp_path / "rw.bin"
    payload_path.write_bytes(b"\x00" * 16)
    valid_header = CONSOLE_FRAME_HEADER_STRUCT.pack(1, 1, 1, 1, 2, 2, 8, 16)

    with ConsoleFrameClient(expected_peer_pid=os.getpid(), timeout=1.0) as frame_client:
        baseline_fds = _open_fd_snapshot()
        # 1. O_RDWR descriptor must be rejected (must be O_RDONLY).
        recv_sock, send_sock = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
        rw_fd = os.open(payload_path, os.O_RDWR)
        try:
            send_sock.sendmsg(
                [valid_header],
                [(socket.SOL_SOCKET, socket.SCM_RIGHTS, struct.pack("i", rw_fd))],
            )
            with pytest.raises(ConsoleFrameError, match="O_RDONLY"):
                frame_client.receive_frame(recv_sock, expected_session=1)
        finally:
            os.close(rw_fd)
            recv_sock.close()
            send_sock.close()
        _assert_no_new_fds(baseline_fds)

        # 2. Multiple SCM_RIGHTS descriptors must be rejected and all closed.
        recv_sock, send_sock = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
        fd1 = os.open(payload_path, os.O_RDONLY)
        fd2 = os.open(payload_path, os.O_RDONLY)
        try:
            send_sock.sendmsg(
                [valid_header],
                [(socket.SOL_SOCKET, socket.SCM_RIGHTS, struct.pack("2i", fd1, fd2))],
            )
            with pytest.raises(ConsoleFrameError, match="expected 1 SCM_RIGHTS"):
                frame_client.receive_frame(recv_sock, expected_session=1)
        finally:
            os.close(fd1)
            os.close(fd2)
            recv_sock.close()
            send_sock.close()
        _assert_no_new_fds(baseline_fds)

        # 3. Pipe FD must be rejected (invalid st_mode).
        recv_sock, send_sock = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
        r_pipe, w_pipe = os.pipe()
        try:
            send_sock.sendmsg(
                [valid_header],
                [(socket.SOL_SOCKET, socket.SCM_RIGHTS, struct.pack("i", r_pipe))],
            )
            with pytest.raises(ConsoleFrameError, match="st_mode"):
                frame_client.receive_frame(recv_sock, expected_session=1)
        finally:
            os.close(r_pipe)
            os.close(w_pipe)
            recv_sock.close()
            send_sock.close()
        _assert_no_new_fds(baseline_fds)

        # 4. Backing file size mismatch must be rejected.
        short_path = tmp_path / "short.bin"
        short_path.write_bytes(b"\x00" * 8)
        recv_sock, send_sock = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
        s_fd = os.open(short_path, os.O_RDONLY)
        try:
            send_sock.sendmsg(
                [valid_header],
                [(socket.SOL_SOCKET, socket.SCM_RIGHTS, struct.pack("i", s_fd))],
            )
            with pytest.raises(ConsoleFrameError, match="size mismatch"):
                frame_client.receive_frame(recv_sock, expected_session=1)
        finally:
            os.close(s_fd)
            recv_sock.close()
            send_sock.close()
        _assert_no_new_fds(baseline_fds)


def test_console_frame_rejects_peer_pid_mismatch_from_real_child(tmp_path):
    payload_path = tmp_path / "child.bin"
    payload_path.write_bytes(b"\x00" * 16)
    header = CONSOLE_FRAME_HEADER_STRUCT.pack(1, 1, 1, 1, 2, 2, 8, 16)

    with ConsoleFrameClient(expected_peer_pid=os.getpid(), timeout=5.0) as frame_client:
        child_script = (
            "import os, socket, struct, sys\n"
            "sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)\n"
            "sock.settimeout(3.0)\n"
            "sock.connect(sys.argv[1])\n"
            "fd = os.open(sys.argv[2], os.O_RDONLY)\n"
            "try:\n"
            "    hdr = bytes.fromhex(sys.argv[3])\n"
            "    try:\n"
            "        sock.sendmsg([hdr], [(socket.SOL_SOCKET, socket.SCM_RIGHTS, struct.pack('i', fd))])\n"
            "        sock.recv(1)\n"
            "    except (BrokenPipeError, ConnectionResetError, OSError):\n"
            "        pass\n"
            "finally:\n"
            "    os.close(fd)\n"
            "    sock.close()\n"
        )
        proc = subprocess.Popen(
            [sys.executable, "-c", child_script, str(frame_client.socket_path), str(payload_path), header.hex()],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        try:
            conn, _ = frame_client._listener.accept()  # type: ignore[union-attr]
            try:
                with pytest.raises(ConsoleFrameError, match="peer PID mismatch"):
                    frame_client.receive_frame(conn, expected_session=1)
            finally:
                conn.close()
        finally:
            _, stderr = proc.communicate(timeout=10)
            assert proc.returncode == 0, stderr.decode(errors="replace")


def test_console_frame_pending_timeout_and_unavailable(tmp_path):
    with ConsoleFrameClient(expected_peer_pid=os.getpid(), timeout=0.08, retry_interval=0.01) as fc:
        class AlwaysPendingRpc:
            def invoke_console_frame(self, session: int, socket_path: Path) -> int:
                del session, socket_path
                return 0

        with pytest.raises(TimeoutError, match="pending"):
            fc.capture(AlwaysPendingRpc(), tmp_path / "never.png")

        class UnavailableRpc:
            def invoke_console_frame(self, session: int, socket_path: Path) -> int:
                del session, socket_path
                return -1

        with pytest.raises(ConsoleFrameError, match="unavailable"):
            fc.capture(UnavailableRpc(), tmp_path / "unavail.png")


def test_mac_key_chord_resolution():
    # Plain ASCII, shifted symbols, special keys, modifier aliases, literal '-', and errors.
    assert resolve_mac_key_chord("a") == ([], 0x00)
    assert resolve_mac_key_chord("A") == ([0x38], 0x00)
    assert resolve_mac_key_chord("!") == ([0x38], 0x12)
    for name in ("|", "bar", "shift-backslash"):
        assert resolve_mac_key_chord(name) == ([0x38], 0x2A)
    assert resolve_mac_key_chord("rshift-bar") == ([0x7B], 0x2A)
    assert resolve_mac_key_chord("underscore") == ([0x38], 0x1B)
    assert resolve_mac_key_chord("-") == ([], 0x1B)
    assert resolve_mac_key_chord("cmd--") == ([0x37], 0x1B)
    assert resolve_mac_key_chord("super-ctrl-alt-shift-return") == ([0x37, 0x36, 0x3A, 0x38], 0x24)
    assert resolve_mac_key_chord("option-tab") == ([0x3A], 0x30)
    assert resolve_mac_key_chord("ctrl-esc") == ([0x36], 0x35)
    assert resolve_mac_key_chord("rshift-left") == ([0x7B], 0x3B)
    with pytest.raises(ValueError, match="unknown key"):
        resolve_mac_key_chord("cmd-notakey")


def test_rpc_console_surface_capture_and_input_verbs(tmp_path):
    width, height = 4, 2
    stride = width * 4
    bgra, expected_rgb = _bgra_test_image(width, height, stride=stride)
    expected_hash = vnc_mod.frame_rgb_fnv1a64(width, height, expected_rgb)
    calls: list[tuple] = []

    class FakeRpc:
        def peer_pid(self) -> int:
            return os.getpid()

        def invoke_console_frame(self, session: int, socket_path: Path) -> int:
            fd = _make_readonly_shm_or_file(tmp_path, bgra, "rpc-console-4x2")

            def _send() -> None:
                try:
                    _send_frame_over_unix(
                        socket_path,
                        (CONSOLE_FRAME_VERSION, session, 3, 12, width, height, stride, len(bgra)),
                        [fd],
                    )
                finally:
                    os.close(fd)

            threading.Thread(target=_send, daemon=True).start()
            return 1

        def mouse_motion_rel(self, dx: int, dy: int) -> None:
            calls.append(("mouse_motion_rel", dx, dy))

        def mouse_rel_mode(self, enabled: bool) -> None:
            calls.append(("mouse_rel_mode", enabled))

        def cursor_point(self) -> tuple[int, int] | None:
            calls.append(("cursor_point",))
            return (123, 45)

        def get_window_frame(self) -> dict[str, object]:
            calls.append(("get_window_frame",))
            return {"x": 0, "y": 0, "width": 800, "height": 600, "position_valid": True, "fullscreen": False}

        def set_window_frame(self, x: int, y: int, w: int, h: int, set_pos: bool = True) -> None:
            calls.append(("set_window_frame", x, y, w, h, set_pos))

        def set_fullscreen(self, want: bool | int | None = None) -> None:
            calls.append(("set_fullscreen", want))

        def input_pointer(self, x: int, y: int) -> None:
            calls.append(("input_pointer", x, y))

        def input_button(self, button: int, down: bool) -> None:
            calls.append(("input_button", button, down))

        def input_key(self, mac_keycode: int, down: bool) -> None:
            calls.append(("input_key", mac_keycode, down))

        def close(self) -> None:
            calls.append(("rpc_close",))

    console = RpcConsole(FakeRpc(), session_id=5, timeout=2.0, owns_rpc=True)
    with console:
        joined_path = tmp_path / "joined.png"
        receipt = console.capture_joined(joined_path)
        assert receipt == {
            "frame_hash": f"{expected_hash:016x}",
            "rgb_fnv1a64": f"{expected_hash:016x}",
            "width": width,
            "height": height,
            "generation": 3,
            "sequence": 12,
            "session": 5,
            "transport": "shm",
        }
        assert joined_path.is_file()

        # Geometry mapping works identically to Vnc.
        console.set_canvas_size(800, 600)
        console.set_guest_geometry(640, 480)
        assert console.canvas_point(414, 287) == (518, 359)
        with pytest.raises(ValueError, match="outside 640x480 screen"):
            console.canvas_point(640, 100)

        # Supported RPC methods forward cleanly.
        console.mouse_rel_mode(True)
        console.mouse_motion_rel(10, -5)
        assert console.cursor_point() == (123, 45)
        assert console.get_window_frame()["width"] == 800
        console.set_window_frame(10, 20, 800, 600, True)
        console.set_fullscreen(True)

        # Pointer move, click, held_click, held_drag, and click_when_converged.
        calls.clear()
        console.pointer_move(25, 35)
        console.move(40, 50, settle=0.0)
        console.click(60, 70, settle=0.0)
        console.click_when_converged(65, 75, settle=0.0)
        console.held_click(80, 90, hold=0.0, settle=0.0)
        held_png = tmp_path / "held.png"
        console.held_click_capture(90, 95, str(held_png), hold=0.0, settle=0.0)
        assert held_png.is_file()
        assert ("input_pointer", 31, 44) in calls
        assert ("input_pointer", 75, 88) in calls
        assert ("input_button", 0, True) in calls
        assert ("input_button", 0, False) in calls

        calls.clear()
        console.held_drag(10, 20, 110, 120, hold=0.0, settle=0.0)
        pointer_pts = [c[1:] for c in calls if c[0] == "input_pointer"]
        assert pointer_pts[0] == console.canvas_point(10, 20)
        assert pointer_pts[-1] == console.canvas_point(110, 120)
        assert len(pointer_pts) == 21
        assert [c for c in calls if c[0] == "input_button"] == [
            ("input_button", 0, True),
            ("input_button", 0, False),
        ]

        # Menus and submenus.
        calls.clear()
        menu_png = tmp_path / "menu.png"
        console.open_menu_and_capture(120, str(menu_png), settle=0.0)
        assert menu_png.is_file()
        assert calls[-1] == ("input_button", 0, False)

        calls.clear()
        console.menu_select(120, 120, 160, settle=0.0)
        assert [c for c in calls if c[0] == "input_button"] == [
            ("input_button", 0, True),
            ("input_button", 0, False),
        ]
        assert [c[1:] for c in calls if c[0] == "input_pointer"][-1] == console.canvas_point(120, 160)

        calls.clear()
        review_png = tmp_path / "review.png"
        console.held_menu_review_select(
            130, 10, str(review_png), lambda _p: (120, 80, 140, 90),
            settle=0.0,
        )
        assert review_png.is_file()
        assert [c for c in calls if c[0] == "input_button"] == [
            ("input_button", 0, True),
            ("input_button", 0, False),
        ]
        assert [c[1:] for c in calls if c[0] == "input_pointer"][-1] == console.canvas_point(130, 85)

        # Cancelled held_menu_review_select moves back over the menu origin before release.
        calls.clear()
        with pytest.raises(RuntimeError, match="abort review"):
            console.held_menu_review_select(
                130, 10, str(review_png),
                lambda _p: (_ for _ in ()).throw(RuntimeError("abort review")),
                settle=0.0,
            )
        assert calls[-2:] == [("input_pointer", *console.canvas_point(130, 10)), ("input_button", 0, False)]

        calls.clear()
        sub_png = tmp_path / "sub.png"
        console.open_submenu_and_capture(120, 160, 80, str(sub_png), settle=0.0)
        assert sub_png.is_file()
        assert calls[-1] == ("input_button", 0, False)

        calls.clear()
        console.submenu_select(120, 160, 80, 240, 140, settle=0.0)
        assert [c[1:] for c in calls if c[0] == "input_pointer"][-1] == console.canvas_point(240, 140)
        assert [c for c in calls if c[0] == "input_button"] == [
            ("input_button", 0, True),
            ("input_button", 0, False),
        ]

        # Key chords, key_down/key_up, type_text, type_text_with_modifier, guarded_keyboard.
        calls.clear()
        console.key("cmd-w")
        assert calls == [
            ("input_key", 0x37, True),
            ("input_key", 0x0D, True),
            ("input_key", 0x0D, False),
            ("input_key", 0x37, False),
        ]

        calls.clear()
        console.key_down("shift")
        console.key_up("shift")
        assert calls == [("input_key", 0x38, True), ("input_key", 0x38, False)]

        calls.clear()
        console.type_text("Hi!", delay=0.0)
        assert calls == [
            ("input_key", 0x38, True), ("input_key", 0x04, True),
            ("input_key", 0x04, False), ("input_key", 0x38, False),
            ("input_key", 0x22, True), ("input_key", 0x22, False),
            ("input_key", 0x38, True), ("input_key", 0x12, True),
            ("input_key", 0x12, False), ("input_key", 0x38, False),
        ]

        calls.clear()
        console.type_text_with_modifier("ab", "lshift", delay=0.0)
        assert calls == [
            ("input_key", 0x38, True),
            ("input_key", 0x00, True), ("input_key", 0x00, False),
            ("input_key", 0x0B, True), ("input_key", 0x0B, False),
            ("input_key", 0x38, False),
        ]

        guard_events: list[str] = []

        class FakeGuard:
            def action(self, fn):
                guard_events.append("action")
                return fn()

        calls.clear()
        guarded = console.guarded_keyboard(FakeGuard())
        guarded.key("return")
        guarded.type_text("a", delay=0.0)
        assert guard_events == ["action", "action"]
        assert calls == [
            ("input_key", 0x24, True), ("input_key", 0x24, False),
            ("input_key", 0x00, True), ("input_key", 0x00, False),
        ]

    assert calls[-1] == ("rpc_close",)


def test_rpc_console_held_menu_cleanup_error(tmp_path):
    class FailingCancelRpc:
        def __init__(self) -> None:
            self.fail_on_pointer = 0

        def peer_pid(self) -> int:
            return os.getpid()

        def invoke_console_frame(self, session: int, socket_path: Path) -> int:
            bgra, _ = _bgra_test_image(2, 2, stride=8)
            fd = _make_readonly_shm_or_file(tmp_path, bgra, "cancel-2x2")

            def _send() -> None:
                try:
                    _send_frame_over_unix(
                        socket_path, (CONSOLE_FRAME_VERSION, session, 1, 1, 2, 2, 8, len(bgra)), [fd],
                    )
                finally:
                    os.close(fd)

            threading.Thread(target=_send, daemon=True).start()
            return 1

        def input_pointer(self, x: int, y: int) -> None:
            self.fail_on_pointer += 1
            if self.fail_on_pointer > 1:
                raise RuntimeError("socket gone during cancel")

        def input_button(self, button: int, down: bool) -> None:
            pass

    with RpcConsole(FailingCancelRpc(), session_id=1, timeout=2.0, owns_rpc=False) as console:
        with pytest.raises(HeldMenuCleanupError, match="cancellation transport failed"):
            console.held_menu_review_select(
                100, 10, str(tmp_path / "r.png"),
                lambda _p: (_ for _ in ()).throw(RuntimeError("review failed")),
                settle=0.0,
            )


def test_session_and_driver_transport_selection_and_owner_pid(tmp_path, monkeypatch):
    # 1. Default transport flips to "shm" when NS_E2E_CONSOLE_TRANSPORT is unset.
    monkeypatch.delenv("NS_E2E_CONSOLE_TRANSPORT", raising=False)
    assert session_mod.resolve_console_transport() == "shm"
    with pytest.raises(ValueError, match="unknown console_transport"):
        session_mod.resolve_console_transport("metal")

    media = tmp_path / "os922.dsk"
    media.write_bytes(b"disk")
    dump_dir = tmp_path / "ui"
    dump_dir.mkdir()
    run_dir = tmp_path / "slot" / "runs" / "r1"
    run_dir.mkdir(parents=True)
    sock_path = tmp_path / "c20.sock"
    boot_log = run_dir / "boot.log"
    gen0 = (
        "[SYSV] osVersion=0x0922\n"
        f"[RPC] C2.0 server listening at {sock_path}\n"
        "[READY] desktop settled\n"
    )
    boot_log.write_text(gen0)
    binary = tmp_path / "SheepShaver"
    binary.write_text("bin")
    identity = session_mod.LifecycleLeaseIdentity(
        lease_path=tmp_path / "slot" / "lease",
        run_dir=run_dir.resolve(),
        rundir_text=str(run_dir.resolve()),
        label="shm-test",
        emulator_pid=os.getpid(),
        wrapper_pid=os.getpid(),
        start=100,
        binary=binary,
    )

    seen_runner_kwargs: list[dict] = []

    class FakeRunner:
        def __init__(self, media_arg, dump_arg, slot_arg, **kwargs):
            seen_runner_kwargs.append(kwargs)
            self.run_dir = run_dir
            self.boot_log = boot_log
            self.guard = SimpleNamespace(identity=identity)
            self.terminated = False

        def start(self) -> None:
            pass

        def verify(self, *, require_live: bool = True) -> None:
            assert require_live in (True, False)

        def action(self, cb):
            return cb()

        def is_running(self) -> bool:
            return True

        def log_text(self) -> str:
            return boot_log.read_text(encoding="utf-8")

        def vnc_port(self) -> int:
            raise AssertionError("SHM/RPC transport must never require a VNC port")

        def guarded_client(self, client):
            return session_mod.LeaseBoundClient(self, client)

        def terminate(self) -> None:
            self.terminated = True

    bgra, expected_rgb = _bgra_test_image(4, 4)
    expected_hash = vnc_mod.frame_rgb_fnv1a64(4, 4, expected_rgb)

    class FakeRpcClient:
        def __init__(self) -> None:
            self.closed = False
            self.input_calls: list[tuple] = []

        def peer_pid(self) -> int:
            return os.getpid()

        def input_pointer(self, x: int, y: int) -> None:
            self.input_calls.append(("input_pointer", x, y))

        def input_button(self, button: int, down: bool) -> None:
            self.input_calls.append(("input_button", button, down))

        def input_key(self, mac_keycode: int, down: bool) -> None:
            self.input_calls.append(("input_key", mac_keycode, down))

        def invoke_console_frame(self, session_id: int, frame_sock: Path) -> int:
            fd = _make_readonly_shm_or_file(tmp_path, bgra, "sess-4x4")

            def _send() -> None:
                try:
                    _send_frame_over_unix(
                        frame_sock,
                        (CONSOLE_FRAME_VERSION, session_id, 1, 1, 4, 4, 16, len(bgra)),
                        [fd],
                    )
                finally:
                    os.close(fd)

            threading.Thread(target=_send, daemon=True).start()
            return 1

        def ui_snapshot(self, nonce: str | None = None, **_kwargs) -> dict[str, object]:
            return {
                "schemaVersion": 1,
                "nonce": nonce or "",
                "ticks": 100,
                "screen": {"width": 4, "height": 4, "depth": 32},
                "windows": [],
            }

        def invoke_get_string(self, method_id: int) -> str:
            assert method_id == rpc.METHOD_UI_SNAPSHOT
            return json.dumps(self.ui_snapshot())

        def close(self) -> None:
            self.closed = True

    monkeypatch.setattr(session_mod, "wait_for_port", lambda *_a, **_kw: pytest.fail("no VNC wait_for_port"))
    monkeypatch.setenv("NS_E2E_CONSOLE_TRANSPORT", "shm")

    fake_rpc = FakeRpcClient()
    sess = session_mod.GuestSession(
        media,
        dump_dir,
        admission_mode="direct",
        runner_factory=FakeRunner,
        vnc_factory=lambda **_kw: pytest.fail("SHM transport must not instantiate Vnc"),
        rpc_factory=lambda endpoint, timeout: fake_rpc,
    )

    assert sess.console_transport == "shm"
    assert sess.extra_env["NS_CONSOLE_OWNER_PID"] == str(os.getpid())
    assert sess.extra_env["NS_CONSOLE_MANAGED"] == "1"

    with sess:
        assert seen_runner_kwargs[0]["extra_env"]["NS_CONSOLE_OWNER_PID"] == str(os.getpid())
        drv = driver_mod.UiDriver(sess)
        sess.snapshot_transport = session_mod.RpcMailboxSnapshotTransport(sess.attach_rpc)
        snap = drv.snapshot(enforce_guards=False)
        assert snap.raw["ticks"] == 100

        out_path = tmp_path / "driver-shm.png"
        drv.capture_screen(out_path)
        assert out_path.is_file()
        with Image.open(out_path) as img:
            rgb = img.convert("RGB")
            assert vnc_mod.frame_rgb_fnv1a64(rgb.width, rgb.height, rgb.tobytes()) == expected_hash

        drv.click(2, 2)
        assert fake_rpc.input_calls == [
            ("input_pointer", 2, 2),
            ("input_button", 0, True),
            ("input_button", 0, False),
        ]

        # Same-PID Restart must not require vnc_port when transport is shm/rpc.
        boot_log.write_text(
            gen0
            + f"{session_mod.RESET_ACK_MARKER}\n"
            + f"{session_mod.CUDA_UNWIND_MARKER}\n"
            + "[SYSV] osVersion=0x0922\n"
            + f"{session_mod.READY_MARKER}\n"
        )
        epoch = sess.await_same_pid_restart(unwind_timeout=1.0, ready_timeout=1.0)
        assert epoch.vnc_port == 0

        drv.close()
        assert fake_rpc.closed is False
        assert sess._console_client is None

    assert fake_rpc.closed is True
    assert sess.runner.terminated is True

    # 2. Standalone SlotRunner and UiDriver(rpc_client=..., console_transport="rpc") wiring.
    monkeypatch.setenv("NS_E2E_CONSOLE_TRANSPORT", "rpc")
    runner = session_mod.SlotRunner(media, dump_dir, slot=1)
    assert runner.console_transport == "rpc"
    assert runner.extra_env["NS_CONSOLE_OWNER_PID"] == str(os.getpid())
    assert runner.extra_env["NS_CONSOLE_MANAGED"] == "1"

    fake_rpc2 = FakeRpcClient()
    drv2 = driver_mod.UiDriver(rpc_client=fake_rpc2, console_transport="rpc")
    out2 = tmp_path / "driver-rpc.png"
    drv2.capture_screen(out2)
    assert out2.is_file()
    drv2.close()
    assert fake_rpc2.closed is True

    # 3. Explicit GuestSession(..., console_transport="vnc") overrides NS_E2E_CONSOLE_TRANSPORT=shm
    #    and forwards console_transport="vnc" to SlotRunner; explicit UiDriver(..., console_transport="shm")
    #    overrides a "vnc" session cleanly.
    monkeypatch.setenv("NS_E2E_CONSOLE_TRANSPORT", "shm")
    explicit_runner_kwargs: list[dict] = []

    class RecordingRunner(FakeRunner):
        def __init__(self, media_arg, dump_arg, slot_arg, **kwargs):
            explicit_runner_kwargs.append(kwargs)
            super().__init__(media_arg, dump_arg, slot_arg, **kwargs)

    vnc_sess = session_mod.GuestSession(
        media,
        dump_dir,
        admission_mode="direct",
        console_transport="vnc",
        runner_factory=RecordingRunner,
        rpc_factory=lambda endpoint, timeout: fake_rpc2,
    )
    assert vnc_sess.console_transport == "vnc"
    assert "NS_CONSOLE_OWNER_PID" not in vnc_sess.extra_env
    with vnc_sess:
        assert explicit_runner_kwargs[0]["console_transport"] == "vnc"
        real_slot_runner = session_mod.SlotRunner(
            media,
            dump_dir,
            slot=2,
            console_transport=explicit_runner_kwargs[0]["console_transport"],
        )
        assert real_slot_runner.console_transport == "vnc"
        assert "NS_CONSOLE_OWNER_PID" not in real_slot_runner.extra_env

        override_drv = driver_mod.UiDriver(vnc_sess, console_transport="shm")
        override_out = tmp_path / "override-shm.png"
        override_drv.capture_screen(override_out)
        assert override_out.is_file()
        override_drv.close()


def test_rpc_console_never_initializes_twisted_reactor(tmp_path):
    code = (
        "import os, socket, struct, sys, threading\n"
        "from pathlib import Path\n"
        "from sse2e import rpc, vnc\n"
        "from sse2e.console_frame import CONSOLE_FRAME_HEADER_STRUCT, ConsoleFrameClient, RpcConsole\n"
        "assert 'twisted' not in sys.modules or not vnc.reactor_stopped()\n"
        "tmp = Path(sys.argv[1])\n"
        "img = tmp / 'frame.bin'\n"
        "img.write_bytes(b'\\xff\\x00\\x00\\xff' * 4)\n"
        "class FakeRpc:\n"
        "    def peer_pid(self): return os.getpid()\n"
        "    def invoke_console_frame(self, sess, sock_path):\n"
        "        fd = os.open(img, os.O_RDONLY)\n"
        "        def send():\n"
        "            c = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)\n"
        "            c.connect(str(sock_path))\n"
        "            hdr = CONSOLE_FRAME_HEADER_STRUCT.pack(1, sess, 1, 1, 2, 2, 8, 16)\n"
        "            c.sendmsg([hdr], [(socket.SOL_SOCKET, socket.SCM_RIGHTS, struct.pack('i', fd))])\n"
        "            try: c.recv(1)\n"
        "            except OSError: pass\n"
        "            c.close()\n"
        "            os.close(fd)\n"
        "        threading.Thread(target=send, daemon=True).start()\n"
        "        return 1\n"
        "with RpcConsole(FakeRpc(), session_id=1) as c:\n"
        "    r = c.capture_joined(tmp / 'out.png')\n"
        "    assert r['transport'] == 'shm'\n"
        "assert not vnc.reactor_stopped()\n"
        "try:\n"
        "    from twisted.internet import reactor\n"
        "    assert not getattr(reactor, '_startedBefore', False)\n"
        "except ImportError:\n"
        "    assert 'twisted' not in sys.modules\n"
        "print('NO_REACTOR_OK')\n"
    )
    proc = subprocess.run(
        [sys.executable, "-c", code, str(tmp_path)],
        cwd=E2E_DIR,
        capture_output=True,
        text=True,
        timeout=30,
    )
    assert proc.returncode == 0, proc.stderr
    assert "NO_REACTOR_OK" in proc.stdout


def test_run_newworld_console_transport_selection_and_shm_main(tmp_path, monkeypatch):
    import run_newworld

    binary = tmp_path / "SheepShaver"
    binary.write_text("binary")

    # Default resolves to "shm" even when libvncserver is present or linkage cannot be probed.
    monkeypatch.delenv("NS_E2E_CONSOLE_TRANSPORT", raising=False)
    monkeypatch.setattr(run_newworld, "binary_supports_vnc", lambda _b: True)
    assert run_newworld.resolve_newworld_console_transport(SimpleNamespace(console_transport=None, pref=[]), binary) == "shm"
    monkeypatch.setattr(run_newworld, "binary_supports_vnc", lambda _b: None)
    assert run_newworld.resolve_newworld_console_transport(SimpleNamespace(console_transport=None, pref=[]), binary) == "shm"
    assert run_newworld.resolve_newworld_console_transport(SimpleNamespace(console_transport="vnc", pref=[]), binary) == "vnc"

    # --without-vnc binaries and --pref vncserver=false flip automatically to "shm".
    assert run_newworld.resolve_newworld_console_transport(
        SimpleNamespace(console_transport=None, pref=["vncserver=false"]), binary
    ) == "shm"
    monkeypatch.setattr(run_newworld, "binary_supports_vnc", lambda _b: False)
    assert run_newworld.resolve_newworld_console_transport(SimpleNamespace(console_transport=None, pref=[]), binary) == "shm"

    # Explicit NS_E2E_CONSOLE_TRANSPORT=shm wins and is stripped cleanly by baseline_environment().
    monkeypatch.setenv("NS_E2E_CONSOLE_TRANSPORT", "shm")
    assert run_newworld.resolve_newworld_console_transport(
        SimpleNamespace(console_transport=None, pref=[]), binary
    ) == "shm"
    assert "NS_E2E_CONSOLE_TRANSPORT" not in run_newworld.baseline_environment(
        {"NS_E2E_CONSOLE_TRANSPORT": "shm", "PATH": "/bin"}
    )
    assert "NS_E2E_CONSOLE_TRANSPORT" in run_newworld.baseline_environment(
        {"NS_E2E_CONSOLE_TRANSPORT": "bogus", "PATH": "/bin"}
    )

    # Full main() dry run with --console-transport shm over mocked SHM + RPC without VNC.
    monkeypatch.delenv("NS_E2E_CONSOLE_TRANSPORT", raising=False)
    monkeypatch.setattr(run_newworld, "binary_supports_vnc", lambda _b: True)
    media = tmp_path / "os922.iso"
    media.write_text("iso")
    run_dir = tmp_path / "slot" / "runs" / "r1"
    run_dir.mkdir(parents=True)
    (tmp_path / "slot" / "lease").write_text("exit_status=0\n")
    (run_dir / "prefs").write_text("vncport 0\n")
    (run_dir / "launch").write_text(f"binary={binary}\n")
    boot_log = run_dir / "boot.log"
    boot_log.write_text(
        "[ARCHITECTURE] architecture=newclassic source=pref\n"
        "[SYSV] osVersion=0x0922\n"
        "[PK-SYSV] DSErr[$AF0]=0000 clean t=5.0s\n"
        "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=500 (8.3s)\n"
        "[RPC] C2.0 server listening at /tmp/fake-newworld.sock\n"
        "[input] mouse capture=ON source=rpc\n"
        "[input] mouse capture=OFF source=rpc\n"
        "[MOTION] absolute path: sent 6 valid samples\n"
        "MTemp x=[80..520] y=[60..380] MOVED\n"
        "[HLE-GUEST-SPAN] REPORT site=test calls=1 served=1 translated=0 refused=0 \n"
        "[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete.\n"
        "[DUMP-DONE] atexit dumps complete\n"
    )
    # Minimal 4x4 distinct-row RGB PNG written when RpcConsole.capture runs.
    bgra = bytearray()
    for y in range(4):
        for x in range(4):
            bgra.extend((10 + x * 40, 20 + y * 40, 200 - x * 20, 255))

    class FakeProc:
        pid = 50
        stdout = None
        exited = False

        def poll(self) -> int | None:
            return 0 if self.exited else None

        def terminate(self) -> None:
            self.exited = True

        def kill(self) -> None:
            self.exited = True

        def wait(self, **_kw) -> int:
            self.exited = True
            return 0

    class FakeReader:
        def __init__(self, _proc) -> None:
            self.thread = SimpleNamespace(join=lambda *_a, **_kw: None)

        def text(self) -> str:
            return f"SLOT=0 RUNDIR={run_dir} EXIT=0 TIMED_OUT=0 LOG={boot_log}\nBOOT-VERDICT: PASS\n"

    class FakeRpcClient:
        def __init__(self) -> None:
            self.moved: list[tuple[int, int]] = []
            self.grab_calls: list[tuple[int, int]] = []
            self.closed = False

        def __enter__(self):
            return self

        def __exit__(self, *_a):
            self.close()

        def peer_pid(self) -> int:
            return os.getpid()

        def invoke_console_frame(self, session_id: int, sock_path: Path) -> int:
            fd = _make_readonly_shm_or_file(tmp_path, bytes(bgra), f"nw-{session_id}")

            def _send() -> None:
                try:
                    _send_frame_over_unix(
                        sock_path, (CONSOLE_FRAME_VERSION, session_id, 1, session_id, 4, 4, 16, len(bgra)), [fd],
                    )
                finally:
                    os.close(fd)

            threading.Thread(target=_send, daemon=True).start()
            return 1

        def input_pointer(self, x: int, y: int) -> None:
            self.moved.append((x, y))

        def invoke_int32(self, method_id: int, arg: int) -> None:
            self.grab_calls.append((method_id, arg))

        def close(self) -> None:
            self.closed = True

    fake_rpc = FakeRpcClient()
    fake_proc = FakeProc()
    identity = run_newworld.LifecycleLeaseIdentity(
        lease_path=tmp_path / "slot" / "lease",
        run_dir=run_dir,
        rundir_text=str(run_dir),
        wrapper_pid=100,
        emulator_pid=os.getpid(),
        start=1000,
        label="newclassic-iso-922",
        binary=binary,
    )
    real_popen = run_newworld.subprocess.Popen
    real_boot_command = run_newworld.boot_command
    seen_boot_commands: list[list[str]] = []

    def spy_boot_command(*a, **kw):
        seen_boot_commands.append(real_boot_command(*a, **kw))
        return ["fake-boot"]

    monkeypatch.setattr(run_newworld, "prepare_baseline_manifest",
                        lambda p, *_a: (p, {"baseline": {"id": "test", "lifecycle_markers": ["[READY] desktop settled"]}, "contract_sha256": "abc"}))
    monkeypatch.setattr(run_newworld, "scenario_and_binary_for",
                        lambda *_a, **_kw: ({"key": "scenario"}, binary, "profile=newclassic-iso-922\nlabel=newclassic-iso-922\n"))
    monkeypatch.setattr(run_newworld, "boot_command", spy_boot_command)
    monkeypatch.setattr(run_newworld.subprocess, "Popen",
                        lambda cmd, *a, **kw: fake_proc if cmd == ["fake-boot"] else real_popen(cmd, *a, **kw))
    monkeypatch.setattr(run_newworld, "OutputReader", FakeReader)
    monkeypatch.setattr(run_newworld, "wait_for_lifecycle_lease", lambda *_a, **_kw: identity)
    monkeypatch.setattr(run_newworld, "revalidate_lifecycle_lease", lambda *_a, **_kw: None)
    monkeypatch.setattr(run_newworld, "wait_for_text", lambda *_a, **_kw: (boot_log.read_text(), 1.0))
    monkeypatch.setattr(run_newworld, "wait_for_socket",
                        lambda *_a, **_kw: pytest.fail("SHM transport must not wait for VNC socket"))
    monkeypatch.setattr(run_newworld, "Vnc",
                        lambda **_kw: pytest.fail("SHM transport must not instantiate Vnc"))
    monkeypatch.setattr(run_newworld, "RpcClient",
                        SimpleNamespace(connect=lambda _p: fake_rpc))
    monkeypatch.setattr(run_newworld.newworld, "assess_frame",
                        lambda p: SimpleNamespace(ok=True, to_dict=lambda: {"ok": True, "path": str(p)}))
    monkeypatch.setattr(run_newworld.newworld, "stable_frame_distance", lambda *_a: 0)
    monkeypatch.setattr(run_newworld.os, "kill", lambda *_a: None)

    def fake_wait_for_shutdown(**_kw):
        fake_proc.exited = True
        return SimpleNamespace(
            timed_out=False, unmeasured=False, exit_code=0, to_dict=lambda: {"outcome": "exited", "verdict": "EXITED"},
        )

    monkeypatch.setattr(run_newworld.shutdown_wait, "wait_for_shutdown", fake_wait_for_shutdown)
    monkeypatch.setattr(run_newworld, "validate_launch_provenance", lambda *_a: "")
    monkeypatch.setattr(run_newworld.newworld, "append_timing_history", lambda *_a, **_kw: None)
    monkeypatch.setattr(run_newworld.time, "sleep", lambda _s: None)

    artifact_dir = tmp_path / "artifacts"
    rc = run_newworld.main([
        "--profile", "newclassic-iso-922",
        "--media", str(media),
        "--binary", str(binary),
        "--runs", "1",
        "--native-nvram", "off",
        "--system-alert", "off",
        "--console-transport", "shm",
        "--verify-pointer",
        "--artifact-dir", str(artifact_dir),
    ])
    assert rc == 0
    saved = json.loads((artifact_dir / "timing.json").read_text())
    assert saved["console_transport"] == "shm"
    assert saved["pointer_sweep_targets"] == len(run_newworld.POINTER_SWEEP_TARGETS)
    assert fake_rpc.moved == list(run_newworld.POINTER_SWEEP_TARGETS)
    # boot_command binds THIS runner process's PID without polluting args.env / scenario_identity.
    assert not any(item.startswith("NS_CONSOLE_OWNER_PID=") for item in saved["env_overlays"])
    assert len(seen_boot_commands) == 1
    assert f"NS_CONSOLE_OWNER_PID={os.getpid()}" in seen_boot_commands[0]
    assert "NS_CONSOLE_MANAGED=1" in seen_boot_commands[0]


def test_run_newworld_ab_never_forwards_parent_console_owner_pid(tmp_path, monkeypatch):
    import run_newworld

    child_cmd = run_newworld.child_run_command(
        SimpleNamespace(
            profile="newworld-e2e-v0228",
            boot_timeout=60.0,
            shutdown_timeout=30.0,
            ab_kind="control",
            console_transport="shm",
            pref=[],
        ),
        str(tmp_path / "m.iso"),
        tmp_path / "child",
        ["NS_FOO=1", f"NS_CONSOLE_OWNER_PID={os.getpid()}", "NS_CONSOLE_MANAGED=1"],
        "off",
    )
    assert "--console-transport" in child_cmd and child_cmd[child_cmd.index("--console-transport") + 1] == "shm"
    assert "NS_FOO=1" in child_cmd
    assert not any(tok.startswith("NS_CONSOLE_OWNER_PID=") for tok in child_cmd)

    # Even when run_ab runs under a --without-vnc / SHM transport, parent args.env must NOT receive
    # NS_CONSOLE_OWNER_PID={parent_pid} and spawned children must receive only child-owned commands.
    media = tmp_path / "os922.iso"
    media.write_text("iso")
    binary = tmp_path / "SheepShaver"
    binary.write_text("bin")
    ab_args = SimpleNamespace(
        artifact_dir=tmp_path / "ab",
        media=str(media),
        profile="newworld-e2e-v0228",
        binary=binary,
        baseline_manifest=None,
        ab_kind="control",
        ab_env="NS_DUMMY_GATE",
        ab_pref=None,
        ab_off_value="0",
        ab_on_value="1",
        aa_calibration=False,
        runs=1,
        boot_timeout=60.0,
        shutdown_timeout=30.0,
        env=[],
        pref=[],
        console_transport="shm",
        host_exclusive=False,
        host_idle_seconds=0.0,
        host_max_other_cpu=100.0,
        host_exclusive_wait=10.0,
        measurement_kind="control",
        arm_label=None,
        native_nvram="off",
        system_alert="off",
        nm_reader="auto",
        slot_exclusive=False,
        wait_finder_scene=False,
        qualify_finder_presentation=False,
        skip_mouse_capture_rpc=False,
    )
    seen_child_cmds: list[list[str]] = []
    monkeypatch.setattr(run_newworld, "prepare_baseline_manifest",
                        lambda p, *_a: (p, {"baseline": {"id": "t"}, "contract_sha256": "abc"}))
    monkeypatch.setattr(run_newworld, "scenario_and_binary_for",
                        lambda *_a, **_kw: ({"key": "s"}, binary, "label=l\n"))
    monkeypatch.setattr(run_newworld, "normalized_scenario_components", lambda *_a: {"a": 1})
    monkeypatch.setattr(run_newworld, "ab_schedule", lambda *_a: ("off",))

    def fake_subproc_run(cmd, **_kw):
        seen_child_cmds.append(list(cmd))
        return SimpleNamespace(returncode=1, stdout="", stderr="")

    monkeypatch.setattr(run_newworld.subprocess, "run", fake_subproc_run)
    run_newworld.run_ab(ab_args)
    assert ab_args.env == []
    assert seen_child_cmds
    assert not any(tok.startswith("NS_CONSOLE_OWNER_PID=") for tok in seen_child_cmds[0])
    assert "--console-transport" in seen_child_cmds[0]


def _load_gesture_contract() -> dict:
    return json.loads(GESTURE_CONTRACT_PATH.read_text(encoding="utf-8"))


class _ScriptedShmRpc:
    """In-memory scriptable RPC + SHM server for offline contract testing."""

    def __init__(self, tmp_path: Path, frames: list[tuple[int, int, int, int, int, bytes]]) -> None:
        self._tmp_path = tmp_path
        self._frames = list(frames)
        self._frame_idx = 0
        self.pid = os.getpid()
        self.events: list[tuple] = []
        self.cursor_samples: list[tuple[int, int] | None] = []
        self._cursor_idx = 0
        self.fullscreen_state = False
        self.window_frame = {
            "x": 0,
            "y": 0,
            "width": frames[0][3] if frames else 640,
            "height": frames[0][4] if frames else 480,
            "position_valid": True,
            "fullscreen": False,
        }
        self.closed = False

    def peer_pid(self) -> int:
        return self.pid

    def invoke_console_frame(self, session: int, sock_path: Path) -> int:
        idx = min(self._frame_idx, len(self._frames) - 1)
        if self._frame_idx < len(self._frames) - 1:
            self._frame_idx += 1
        frame_session, gen, seq, width, height, bgra = self._frames[idx]
        effective_session = session if frame_session is None else frame_session
        stride = width * 4
        fd = _make_readonly_shm_or_file(self._tmp_path, bgra, f"scripted-{idx}-{gen}-{seq}")

        def _send() -> None:
            try:
                _send_frame_over_unix(
                    sock_path,
                    (CONSOLE_FRAME_VERSION, effective_session, gen, seq, width, height, stride, len(bgra)),
                    [fd],
                )
            finally:
                os.close(fd)

        threading.Thread(target=_send, daemon=True).start()
        return 1

    def input_pointer(self, x: int, y: int) -> None:
        self.events.append(("pointer", x, y))

    def input_button(self, button: int, down: bool | int) -> None:
        self.events.append(("button", int(button), bool(down)))

    def input_key(self, code: int, down: bool | int) -> None:
        self.events.append(("key", int(code), bool(down)))

    def cursor_point(self) -> tuple[int, int] | None:
        if not self.cursor_samples:
            return None
        idx = min(self._cursor_idx, len(self.cursor_samples) - 1)
        self._cursor_idx += 1
        return self.cursor_samples[idx]

    def get_window_frame(self) -> dict[str, object]:
        return dict(self.window_frame)

    def set_window_frame(self, x: int, y: int, width: int, height: int, set_pos: bool = True) -> None:
        self.events.append(("set_window_frame", x, y, width, height, bool(set_pos)))
        self.window_frame.update({"x": x, "y": y, "width": width, "height": height})

    def set_fullscreen(self, want: bool | int | None = None) -> None:
        self.events.append(("set_fullscreen", want))
        self.fullscreen_state = bool(want) if want is not None else not self.fullscreen_state
        self.window_frame["fullscreen"] = self.fullscreen_state

    def close(self) -> None:
        self.closed = True


def test_shared_gesture_contract_geometry_and_region_capture(tmp_path):
    contract = _load_gesture_contract()
    assert contract["schema_version"] == 1

    # 1. Geometry mapping & out-of-bounds rejections.
    fake_rpc = _ScriptedShmRpc(tmp_path, [(1, 1, 1, 640, 480, b"\x00" * (640 * 480 * 4))])
    with RpcConsole(fake_rpc, session_id=1, timeout=2.0) as console:
        for case in contract["geometry_mapping_cases"]:
            gw, gh = case["guest_size"]
            cw, ch = case["canvas_size"]
            gx, gy = case["guest_point"]
            console.set_guest_geometry(gw, gh)
            console.set_canvas_size(cw, ch)
            if case["expect_error"]:
                with pytest.raises(ValueError):
                    console.canvas_point(gx, gy)
            else:
                assert list(console.canvas_point(gx, gy)) == case["expected_canvas_point"], case["id"]

    # 2. Region crop rects, scaling, pixel fidelity, and bounds rejections against real SHM.
    for case in contract["region_capture_cases"]:
        cw, ch = case["canvas_size"]
        box = tuple(case["box"])
        guest_size = tuple(case["guest_size"]) if case["guest_size"] is not None else None
        if case["expect_error"]:
            with pytest.raises(ValueError):
                map_region_to_canvas(box, guest_size, (cw, ch))
            continue
        assert list(map_region_to_canvas(box, guest_size, (cw, ch))) == case["expected_canvas_crop"], case["id"]

    # End-to-end SHM pixel verification on scaled + unscaled + VNC-5arg capture_region.
    for idx, case in enumerate([c for c in contract["region_capture_cases"] if not c["expect_error"]]):
        cw, ch = case["canvas_size"]
        bgra, expected_rgb = _bgra_test_image(cw, ch)
        rpc_srv = _ScriptedShmRpc(tmp_path, [(1, 1, 1, cw, ch, bgra)])
        with RpcConsole(rpc_srv, session_id=1, timeout=2.0) as console:
            if case["guest_size"] is not None:
                console.set_guest_geometry(*case["guest_size"])
            out_png = tmp_path / f"region-{idx}.png"
            cropped = console.capture_region(tuple(case["box"]), path=out_png)
            assert list(cropped.size) == case["expected_size"], case["id"]
            assert out_png.is_file()
            c_left, c_top, c_right, c_bottom = case["expected_canvas_crop"]
            full_img = Image.frombytes("RGB", (cw, ch), expected_rgb)
            assert cropped.tobytes() == full_img.crop((c_left, c_top, c_right, c_bottom)).tobytes()
            with Image.open(out_png) as saved:
                assert saved.convert("RGB").tobytes() == cropped.tobytes()

    # Reject out-of-bounds region boxes via RpcConsole.capture_region without writing output.
    bgra_small, _ = _bgra_test_image(640, 480)
    rpc_oob = _ScriptedShmRpc(tmp_path, [(1, 1, 1, 640, 480, bgra_small)])
    with RpcConsole(rpc_oob, session_id=1, timeout=2.0) as console:
        for case in [c for c in contract["region_capture_cases"] if c["expect_error"]]:
            if case["guest_size"] is not None:
                console.set_guest_geometry(*case["guest_size"])
            else:
                console.set_guest_geometry(None, None)
            bad_png = tmp_path / f"bad-{case['id']}.png"
            with pytest.raises(ValueError):
                console.capture_region(tuple(case["box"]), path=bad_png)
            assert not bad_png.exists()

    # VNC-compatible 5-arg capture_region(path, x, y, width, height) in canvas coords.
    bgra_40, rgb_40 = _bgra_test_image(40, 30)
    rpc_5arg = _ScriptedShmRpc(tmp_path, [(1, 1, 1, 40, 30, bgra_40)])
    with RpcConsole(rpc_5arg, session_id=1, timeout=2.0) as console:
        out_5arg = tmp_path / "five-arg.png"
        cropped_5 = console.capture_region(str(out_5arg), 8, 6, 16, 12)
        assert cropped_5.size == (16, 12)
        assert out_5arg.is_file()
        expected_crop = Image.frombytes("RGB", (40, 30), rgb_40).crop((8, 6, 24, 18))
        assert cropped_5.tobytes() == expected_crop.tobytes()


def test_shared_gesture_contract_keyboard_convergence_and_held_menus(tmp_path):
    contract = _load_gesture_contract()
    bgra_640, _ = _bgra_test_image(16, 16)

    # 1. Keyboard cases: chords, special keys, typed text, modifier-held text, invalid rejection.
    kb_rpc = _ScriptedShmRpc(tmp_path, [(1, 1, 1, 16, 16, bgra_640)])
    with RpcConsole(kb_rpc, session_id=1, timeout=2.0) as console:
        for case in contract["keyboard_cases"]["chords"]:
            kb_rpc.events.clear()
            console.key(case["name"])
            got = [[ev[1], ev[2]] for ev in kb_rpc.events if ev[0] == "key"]
            assert got == case["expected_events"], case["id"]

        for case in contract["keyboard_cases"]["type_text"]:
            kb_rpc.events.clear()
            console.type_text(case["text"], delay=0.0)
            got = [[ev[1], ev[2]] for ev in kb_rpc.events if ev[0] == "key"]
            assert got == case["expected_events"], case["id"]

        for case in contract["keyboard_cases"]["type_text_with_modifier"]:
            kb_rpc.events.clear()
            console.type_text_with_modifier(case["text"], case["modifier"], delay=0.0)
            got = [[ev[1], ev[2]] for ev in kb_rpc.events if ev[0] == "key"]
            assert got == case["expected_events"], case["id"]

        for bad in contract["keyboard_cases"]["invalid_inputs_emit_no_events"]:
            kb_rpc.events.clear()
            with pytest.raises(ValueError):
                if bad["kind"] == "key":
                    console.key(bad["value"])
                elif bad["kind"] == "type_text":
                    console.type_text(bad["value"], delay=0.0)
                elif bad["kind"] == "type_text_with_modifier":
                    console.type_text_with_modifier(bad["value"], bad["modifier"], delay=0.0)
            assert kb_rpc.events == [], bad

    # 2. Pointer convergence cases (tolerance pass + unconverged timeout without click).
    for case in contract["pointer_convergence_cases"]:
        conv_rpc = _ScriptedShmRpc(tmp_path, [(1, 1, 1, *case["canvas_size"], b"\x00" * 4)])
        conv_rpc.cursor_samples = [tuple(pt) for pt in case["cursor_samples"]]
        with RpcConsole(conv_rpc, session_id=1, timeout=2.0) as console:
            console.set_guest_geometry(*case["guest_size"])
            console.set_canvas_size(*case["canvas_size"])
            tx, ty = case["target_guest_point"]
            if case["expect_click"]:
                console.click_when_converged(
                    tx,
                    ty,
                    settle=0.2,
                    verify_cursor=True,
                    tolerance=case["tolerance_px"],
                    poll_interval=0.0,
                )
                assert ("pointer", *case["expected_canvas_point"]) in conv_rpc.events
                assert [ev for ev in conv_rpc.events if ev[0] == "button"] == [
                    ("button", 0, True),
                    ("button", 0, False),
                ]
            else:
                with pytest.raises(TimeoutError, match="did not converge"):
                    console.click_when_converged(
                        tx,
                        ty,
                        settle=0.03,
                        verify_cursor=True,
                        tolerance=case["tolerance_px"],
                        poll_interval=0.01,
                    )
                assert not any(ev[0] == "button" for ev in conv_rpc.events)

    # 3. Held menus & drag interpolations.
    held_cases = contract["held_menu_and_drag_cases"]
    bgra_full, _ = _bgra_test_image(640, 480)
    drag_rpc = _ScriptedShmRpc(tmp_path, [(1, 1, 1, 640, 480, bgra_full)])
    with RpcConsole(drag_rpc, session_id=1, timeout=2.0) as console:
        for interp in held_cases["drag_interpolations"]:
            drag_rpc.events.clear()
            console.held_drag(*interp["from"], *interp["to"], settle=0.0, hold=0.0)
            pts = [list(ev[1:]) for ev in drag_rpc.events if ev[0] == "pointer"]
            assert pts[0] == interp["from"], interp["id"]
            assert pts[1:] == interp["expected_points"], interp["id"]
            assert len(pts[1:]) == interp["expected_step_count"], interp["id"]

        menu_cfg = held_cases["menu_select"]
        drag_rpc.events.clear()
        console.menu_select(menu_cfg["menu"][0], menu_cfg["item"][0], menu_cfg["item"][1], menu_y=menu_cfg["menu"][1], settle=0.0)
        m_pts = [list(ev[1:]) for ev in drag_rpc.events if ev[0] == "pointer"]
        m_btns = [[ev[1], ev[2]] for ev in drag_rpc.events if ev[0] == "button"]
        assert m_pts[0] == menu_cfg["expected_first_pointer"]
        assert m_pts[-1] == menu_cfg["expected_last_pointer"]
        assert m_btns == menu_cfg["expected_buttons"]

        # Crossing a neighbouring title with the button down opens that menu instead.
        title_drag = held_cases["menu_title_drag"]
        (tx, ty), (ix, iy) = title_drag["menu"], title_drag["item"]
        bounds = (ix - 5, iy - 5, ix + 5, iy + 5)
        title_png = str(tmp_path / "title-drag.png")
        for gesture in (
            lambda: console.menu_select(tx, ix, iy, menu_y=ty, settle=0.0),
            lambda: console.held_menu_review_select(tx, ty, title_png, lambda _p: bounds, settle=0.0),
            lambda: console.open_submenu_and_capture(tx, ix, iy, title_png, menu_y=ty, settle=0.0),
            lambda: console.submenu_select(tx, ix, iy, ix + 80, iy + 40, menu_y=ty, settle=0.0),
        ):
            drag_rpc.events.clear()
            gesture()
            t_pts = [list(ev[1:]) for ev in drag_rpc.events if ev[0] == "pointer"]
            assert title_drag["expected_corner"] in t_pts and title_drag["item"] in t_pts
            assert all(x == tx for x, y in t_pts if y < title_drag["bar_height"]), t_pts

        open_cfg = held_cases["open_menu_and_capture"]
        drag_rpc.events.clear()
        menu_png = tmp_path / "open-menu.png"
        console.open_menu_and_capture(open_cfg["menu"][0], str(menu_png), menu_y=open_cfg["menu"][1], settle=0.0)
        assert menu_png.is_file()
        assert drag_rpc.events[0] == ("pointer", *open_cfg["menu"])
        assert drag_rpc.events[1] == ("button", 0, True)
        assert drag_rpc.events[-2:] == [("pointer", *open_cfg["menu"]), ("button", 0, False)]

        hc_cfg = held_cases["held_click"]
        drag_rpc.events.clear()
        console.held_click(*hc_cfg["target"], settle=0.0, hold=0.0)
        assert [list(ev) for ev in drag_rpc.events] == hc_cfg["expected_sequence"]

        osub_cfg = held_cases["open_submenu_and_capture"]
        drag_rpc.events.clear()
        osub_png = tmp_path / "open-submenu.png"
        console.open_submenu_and_capture(
            osub_cfg["menu"][0], osub_cfg["item"][0], osub_cfg["item"][1],
            str(osub_png), menu_y=osub_cfg["menu"][1], settle=0.0,
        )
        assert osub_png.is_file()
        sub_pts = [list(ev[1:]) for ev in drag_rpc.events if ev[0] == "pointer"]
        assert sub_pts[0] == osub_cfg["expected_first_pointer"]
        assert sub_pts[-2] == osub_cfg["expected_drag_end"]
        assert [list(ev) for ev in drag_rpc.events[-2:]] == osub_cfg["expected_cancel_tail"]

        review_cfg = held_cases["held_menu_review_select"]
        drag_rpc.events.clear()
        rev_png = tmp_path / "review-menu.png"
        console.held_menu_review_select(
            *review_cfg["origin"], str(rev_png), lambda _p: tuple(review_cfg["valid_bounds"]), settle=0.0
        )
        r_pts = [list(ev[1:]) for ev in drag_rpc.events if ev[0] == "pointer"]
        assert r_pts[-1] == review_cfg["expected_target"]
        for cancel in review_cfg["cancel_cases"]:
            if "guest_size" in cancel:
                console.set_guest_geometry(*cancel["guest_size"])
            else:
                console.set_guest_geometry(None, None)
            drag_rpc.events.clear()
            with pytest.raises(ValueError):
                console.held_menu_review_select(
                    *review_cfg["origin"], str(rev_png), lambda _p, b=cancel["bounds"]: tuple(b), settle=0.0
                )
            assert [list(ev) for ev in drag_rpc.events[-2:]] == [
                [ev[0], *ev[1:]] for ev in review_cfg["expected_cancel_tail"]
            ], cancel["id"]

        console.set_guest_geometry(None, None)
        sub_cfg = held_cases["submenu_select"]
        drag_rpc.events.clear()
        console.submenu_select(
            sub_cfg["menu"][0], sub_cfg["parent"][0], sub_cfg["parent"][1],
            sub_cfg["item"][0], sub_cfg["item"][1], menu_y=sub_cfg["menu"][1], settle=0.0,
        )
        s_pts = [list(ev[1:]) for ev in drag_rpc.events if ev[0] == "pointer"]
        # Verify horizontal entry before vertical descent via exact waypoint order.
        w_indices = [s_pts.index(wp) for wp in sub_cfg["expected_waypoints"]]
        assert w_indices == sorted(w_indices)
        assert [[ev[1], ev[2]] for ev in drag_rpc.events if ev[0] == "button"] == sub_cfg["expected_buttons"]


def test_desktop_geometry_and_fullscreen_resize_handling(tmp_path):
    contract = _load_gesture_contract()
    for case in contract["resize_and_geometry_cases"]:
        init = case["initial"]
        res = case["resized"]
        bgra_init, _ = _bgra_test_image(*init["size"])
        bgra_res, _ = _bgra_test_image(*res["size"])
        rpc_srv = _ScriptedShmRpc(
            tmp_path,
            [
                (1, init["generation"], init["sequence"], *init["size"], bgra_init),
                (1, res["generation"], res["sequence"], *res["size"], bgra_res),
            ],
        )
        with RpcConsole(rpc_srv, session_id=1, timeout=2.0) as console:
            console.set_guest_geometry(*case["guest_size"])
            before = console.capture_joined(tmp_path / f"{case['id']}-before.png")
            assert before["generation"] == init["generation"]
            assert console.canvas_size == tuple(init["size"])
            assert console.resize_count == 0

            if "fullscreen" in case["id"]:
                console.set_fullscreen(True)
                assert console.get_window_frame()["fullscreen"] is True
            else:
                console.set_window_frame(0, 0, *res["size"], set_pos=True)
                assert console.get_window_frame()["width"] == res["size"][0]

            settled = console.wait_for_frame_resize(
                min_generation=res["generation"],
                expected_size=tuple(res["size"]),
                timeout=1.0,
                poll_interval=0.0,
            )
            assert settled.header.generation == res["generation"]
            assert console.canvas_size == tuple(res["size"])
            assert console.resize_count == 1

            cropped = console.capture_region(tuple(case["guest_box"]))
            assert list(cropped.size) == case["expected_resized_crop_size"], case["id"]

    # Reject monotonic generation or sequence regressions as stale_frame.
    bgra_16, _ = _bgra_test_image(16, 16)
    reg_rpc = _ScriptedShmRpc(
        tmp_path,
        [
            (1, 3, 5, 16, 16, bgra_16),
            (1, 2, 9, 16, 16, bgra_16),  # generation regressed 3 -> 2
        ],
    )
    with RpcConsole(reg_rpc, session_id=1, timeout=2.0) as console:
        console.capture(tmp_path / "gen3.png")
        with pytest.raises(StaleConsoleSessionError) as caught:
            console.capture(tmp_path / "gen2.png")
        assert caught.value.reason == "stale_frame"


def test_stale_session_rejection_and_restart_reconnect_contract(tmp_path, monkeypatch):
    contract = _load_gesture_contract()
    cases = {case["cause"]: case for case in contract["stale_session_cases"]}

    # 1. Resize case: pinned generation / ConsoleSessionBinding rejects resize deterministically,
    #    while unpinned capture_region adapts cleanly to the resized frame.
    resize_case = cases["resize"]
    b = resize_case["before"]
    a = resize_case["after"]
    bgra_b, _ = _bgra_test_image(*b["canvas_size"])
    bgra_a, _ = _bgra_test_image(*a["canvas_size"])
    res_rpc = _ScriptedShmRpc(
        tmp_path,
        [
            (b["session_id"], b["generation"], 1, *b["canvas_size"], bgra_b),
            (a["session_id"], a["generation"], 2, *a["canvas_size"], bgra_a),
            (a["session_id"], a["generation"], 3, *a["canvas_size"], bgra_a),
        ],
    )
    with RpcConsole(res_rpc, session_id=b["session_id"], timeout=2.0) as console:
        console.capture(tmp_path / "pre-resize.png")
        binding = console.session_binding()
        assert isinstance(binding, ConsoleSessionBinding)
        assert binding.generation == b["generation"]
        with pytest.raises(StaleConsoleSessionError) as caught:
            console.capture_region((0, 0, 100, 100), expected_binding=binding)
        assert caught.value.reason == resize_case["expected_rejection_reason"]
        assert console.capture_region((0, 0, 100, 100)).size == (100, 100)

    # 2. Exit case: peer PID change or explicit peer exit invalidates console deterministically.
    exit_case = cases["exit"]
    eb = exit_case["before"]
    ea = exit_case["after"]
    exit_rpc = _ScriptedShmRpc(tmp_path, [(eb["session_id"], eb["generation"], 1, *eb["canvas_size"], bgra_b)])
    exit_rpc.pid = eb["peer_pid"]
    with RpcConsole(exit_rpc, session_id=eb["session_id"], expected_peer_pid=eb["peer_pid"], timeout=2.0) as console:
        console.pointer_move(10, 10)
        exit_rpc.pid = ea["peer_pid"]
        with pytest.raises(StaleConsoleSessionError) as caught_exit:
            console.click(10, 10, settle=0.0)
        assert caught_exit.value.reason == exit_case["expected_rejection_reason"]
        assert console.is_stale is True

    # 3. Restart case: GuestSession.await_same_pid_restart invalidates epoch-0 RpcConsole,
    #    advances console_session_id, and allows clean reconnect_console / attach_console.
    restart_case = cases["restart"]
    rb = restart_case["before"]
    ra = restart_case["after"]
    media = tmp_path / "os922.dsk"
    media.write_bytes(b"disk")
    dump_dir = tmp_path / "ui"
    dump_dir.mkdir()
    run_dir = tmp_path / "slot" / "runs" / "r1"
    run_dir.mkdir(parents=True)
    sock_path = tmp_path / "c20.sock"
    boot_log = run_dir / "boot.log"
    gen0 = f"[SYSV] osVersion=0x0922\n[RPC] C2.0 server listening at {sock_path}\n{session_mod.READY_MARKER}\n"
    boot_log.write_text(gen0)
    binary = tmp_path / "SheepShaver"
    binary.write_text("bin")
    identity = session_mod.LifecycleLeaseIdentity(
        lease_path=tmp_path / "slot" / "lease",
        run_dir=run_dir.resolve(),
        rundir_text=str(run_dir.resolve()),
        label="restart-test",
        emulator_pid=os.getpid(),
        wrapper_pid=os.getpid(),
        start=100,
        binary=binary,
    )

    class FakeRunner:
        def __init__(self, *_a, **_kw):
            self.run_dir = run_dir
            self.boot_log = boot_log
            self.guard = SimpleNamespace(identity=identity)

        def start(self):
            pass

        def verify(self, *, require_live=True):
            del require_live

        def action(self, cb):
            return cb()

        def is_running(self):
            return True

        def log_text(self):
            return boot_log.read_text(encoding="utf-8")

        def guarded_client(self, client):
            return session_mod.LeaseBoundClient(self, client)

        def terminate(self):
            pass

    sess_rpc = _ScriptedShmRpc(
        tmp_path,
        [
            (rb["session_id"], rb["generation"], 1, *rb["canvas_size"], bgra_b),
            (ra["session_id"], ra["generation"], 1, *ra["canvas_size"], bgra_b),
        ],
    )
    sess = session_mod.GuestSession(
        media,
        dump_dir,
        admission_mode="direct",
        console_transport="shm",
        runner_factory=FakeRunner,
        rpc_factory=lambda _ep, _to: sess_rpc,
    )
    with sess:
        c0 = sess.attach_console()
        raw_c0 = c0.client
        assert raw_c0.session_id == 1 and raw_c0.epoch == 0
        c0.capture(tmp_path / "epoch0.png")

        boot_log.write_text(
            gen0
            + f"{session_mod.RESET_ACK_MARKER}\n"
            + f"{session_mod.CUDA_UNWIND_MARKER}\n"
            + "[SYSV] osVersion=0x0922\n"
            + f"{session_mod.READY_MARKER}\n"
        )
        epoch = sess.await_same_pid_restart(unwind_timeout=1.0, ready_timeout=1.0)
        assert epoch.epoch == 1
        assert sess.console_session_id == 2
        assert sess._console_client is None

        # Pre-restart console handle rejects further operations deterministically.
        with pytest.raises(StaleConsoleSessionError) as caught_restart:
            raw_c0.click(10, 10, settle=0.0)
        assert caught_restart.value.reason == restart_case["expected_rejection_reason"]

        # Reconnecting attaches a fresh epoch-1, session-2 RpcConsole cleanly.
        c1 = sess.reconnect_console()
        assert c1.client is not raw_c0
        assert c1.client.session_id == 2 and c1.client.epoch == 1
        receipt = c1.capture_joined(tmp_path / "epoch1.png")
        assert receipt["session"] == 2
        assert receipt["generation"] == ra["generation"]

    # Session close marks the epoch-1 console stale with reason="exit".
    with pytest.raises(StaleConsoleSessionError) as caught_post_close:
        c1.client.pointer_move(5, 5)
    assert caught_post_close.value.reason == "exit"

    # 4. Stale-frame case: generation and same-generation sequence regressions reject deterministically.
    sf_case = cases["stale_frame"]
    sfb = sf_case["before"]
    bgra_sf, _ = _bgra_test_image(*sfb["canvas_size"])
    for variant in sf_case["after_variants"]:
        sf_rpc = _ScriptedShmRpc(
            tmp_path,
            [
                (sfb["session_id"], sfb["generation"], sfb["sequence"], *sfb["canvas_size"], bgra_sf),
                (sfb["session_id"], variant["generation"], variant["sequence"], *sfb["canvas_size"], bgra_sf),
            ],
        )
        with RpcConsole(sf_rpc, session_id=sfb["session_id"], timeout=2.0) as console:
            console.capture(tmp_path / f"sf-before-{variant['id']}.png")
            with pytest.raises(StaleConsoleSessionError) as caught_sf:
                console.capture(tmp_path / f"sf-after-{variant['id']}.png")
            assert caught_sf.value.reason == sf_case["expected_rejection_reason"], variant["id"]


def test_rpc_console_key_rolls_back_partial_modifiers_on_failure(tmp_path):
    bgra_16, _ = _bgra_test_image(16, 16)
    events: list[tuple[int, bool]] = []

    class PartialFailKeyRpc(_ScriptedShmRpc):
        def input_key(self, code: int, down: bool | int) -> None:
            events.append((int(code), bool(down)))
            if code == 0x38 and down:
                raise RuntimeError("second modifier failed")

    with RpcConsole(PartialFailKeyRpc(tmp_path, [(1, 1, 1, 16, 16, bgra_16)]), session_id=1) as console:
        with pytest.raises(RuntimeError, match="second modifier failed"):
            console.key("cmd-shift-w")
    assert events == [(0x37, True), (0x38, True), (0x37, False)]
