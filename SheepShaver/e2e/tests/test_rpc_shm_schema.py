"""Offline parity and read-contract tests for generated RPC/SHM schema (#98 6C, #157 B)."""
from __future__ import annotations

import json
import re
import socket
import struct
import threading
from pathlib import Path

import pytest

from sse2e import console_frame, rpc, session, uidump, volumes


REPO_ROOT = Path(__file__).resolve().parents[3]
SCHEMA_PATH = REPO_ROOT / "tools" / "rpc_schema.json"
RPC_H_PATH = REPO_ROOT / "SheepShaver" / "src" / "Unix" / "rpc.h"
CONSOLE_FRAME_H_PATH = REPO_ROOT / "SheepShaver" / "src" / "include" / "console_frame.h"
RUST_RPC_PATH = REPO_ROOT / "SheepStation" / "src-tauri" / "src" / "rpc_client.rs"
RUST_SHM_PATH = REPO_ROOT / "SheepStation" / "src-tauri" / "src" / "console_frame.rs"


def _recv_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError("peer closed")
        buf.extend(chunk)
    return bytes(buf)


def _read_request(sock: socket.socket) -> tuple[int, list[tuple[int, int | str]]]:
    start, method = struct.unpack("!2i", _recv_exact(sock, 8))
    assert start == rpc.RPC_MESSAGE_START
    args: list[tuple[int, int | str]] = []
    while True:
        tag = struct.unpack("!i", _recv_exact(sock, 4))[0]
        if tag == rpc.RPC_MESSAGE_END:
            return method, args
        if tag == rpc.RPC_TYPE_INT32:
            args.append((tag, struct.unpack("!i", _recv_exact(sock, 4))[0]))
        elif tag == rpc.RPC_TYPE_UINT32:
            args.append((tag, struct.unpack("!I", _recv_exact(sock, 4))[0]))
        elif tag == rpc.RPC_TYPE_STRING:
            length = struct.unpack("!i", _recv_exact(sock, 4))[0]
            args.append((tag, _recv_exact(sock, length).decode("utf-8")))
        else:
            raise AssertionError(f"unexpected wire tag {tag}")


def _send_string_reply(sock: socket.socket, payload: str) -> None:
    encoded = payload.encode("utf-8")
    sock.sendall(
        struct.pack("!3i", rpc.RPC_MESSAGE_REPLY, rpc.RPC_TYPE_STRING, len(encoded))
        + encoded
        + struct.pack("!2i", rpc.RPC_MESSAGE_END, rpc.RPC_MESSAGE_ACK)
    )


def test_cross_language_rpc_method_id_and_framing_parity():
    schema = json.loads(SCHEMA_PATH.read_text(encoding="utf-8"))
    rpc_h = RPC_H_PATH.read_text(encoding="utf-8")
    rust_rpc = RUST_RPC_PATH.read_text(encoding="utf-8")

    for method in schema["rpc_methods"]:
        mid = int(method["id"])
        c_name = method["c_name"]
        short_name = method["short_name"]
        assert re.search(rf"\b{re.escape(c_name)}\s*=\s*{mid}\b", rpc_h), (
            f"missing {c_name} = {mid} in rpc.h"
        )
        assert re.search(
            rf"\bpub const {re.escape(short_name)}:\s*i32\s*=\s*{mid};", rust_rpc
        ), f"missing {short_name}: i32 = {mid} in rpc_client.rs"
        assert getattr(rpc, short_name) == mid

    assert rpc.METHOD_GUEST_AGENT_REQUEST == 75
    assert "47 was retired" in rpc_h
    assert volumes.METHOD_VOLUME_LIST == rpc.METHOD_VOLUME_LIST == 37
    assert session.METHOD_UI_SNAPSHOT == rpc.METHOD_UI_SNAPSHOT == 17

    for msg in schema["rpc_messages"]:
        assert getattr(rpc, msg["name"]) == msg["value"]
        assert re.search(
            rf"\bpub const {re.escape(msg['name'])}:\s*i32\s*=\s*{int(msg['value'])};",
            rust_rpc,
        )
    for rtype in schema["rpc_types"]:
        assert getattr(rpc, rtype["name"]) == rtype["value"]
        assert re.search(rf"\b{re.escape(rtype['name'])}\s*=\s*{int(rtype['value'])}\b", rpc_h)

    assert rpc.MAX_RPC_STRING_BYTES == schema["framing_bounds"]["MAX_RPC_STRING_BYTES"]
    assert rpc.MAX_RPC_ARRAY_BYTES == schema["framing_bounds"]["MAX_RPC_ARRAY_BYTES"]


def test_cross_language_shm_console_frame_header_and_constants_parity():
    schema = json.loads(SCHEMA_PATH.read_text(encoding="utf-8"))
    cf = schema["console_frame"]
    cf_h = CONSOLE_FRAME_H_PATH.read_text(encoding="utf-8")
    rust_shm = RUST_SHM_PATH.read_text(encoding="utf-8")

    assert console_frame.CONSOLE_FRAME_VERSION == cf["version"] == 1
    assert console_frame.CONSOLE_FRAME_MAX_DIMENSION == cf["max_dimension"] == 4096
    assert console_frame.CONSOLE_FRAME_MAX_PIXELS == cf["max_pixels"] == 4096 * 2160
    assert console_frame.CONSOLE_FRAME_MAX_BYTES == cf["max_bytes"] == 256 * 1024 * 1024
    assert console_frame.CONSOLE_FRAME_HEADER_SIZE == cf["header_size_bytes"] == 64
    assert console_frame.CONSOLE_FRAME_HEADER_STRUCT.format == cf["header_struct_format"] == "<8Q"

    assert re.search(rf"\bCONSOLE_FRAME_VERSION\s*=\s*{cf['version']}\b", cf_h)
    assert re.search(rf"\bCONSOLE_FRAME_MAX_DIMENSION\s*=\s*{cf['max_dimension']}\b", cf_h)
    assert re.search(rf"\bCONSOLE_FRAME_MAX_PIXELS\s*=\s*{cf['max_pixels']}\b", cf_h)
    assert re.search(rf"\bCONSOLE_FRAME_MAX_BYTES\s*=\s*{cf['max_bytes']}\b", cf_h)
    fields_pattern = r",\s*".join(re.escape(f) for f in cf["header_fields"])
    assert re.search(rf"uint64_t\s+{fields_pattern}\s*;", cf_h)

    assert re.search(rf"pub const CONSOLE_FRAME_VERSION:\s*u64\s*=\s*{cf['version']};", rust_shm)
    assert re.search(
        rf"pub const CONSOLE_FRAME_MAX_DIMENSION:\s*u32\s*=\s*{cf['max_dimension']};", rust_shm
    )
    assert re.search(
        rf"pub const CONSOLE_FRAME_MAX_PIXELS:\s*u64\s*=\s*{cf['max_pixels']};", rust_shm
    )
    assert re.search(
        rf"pub const CONSOLE_FRAME_MAX_BYTES:\s*usize\s*=\s*{cf['max_bytes']};", rust_shm
    )
    for field in cf["header_fields"]:
        assert re.search(rf"\bpub {re.escape(field)}:\s*u64,", rust_shm)


def test_capability_tiers_and_in_scope_read_specs():
    expected_read_ids = {14, 17, 37, 41, 46, 48, 51, 61, 66, 68, 70, 71}
    assert set(rpc.RPC_READ_METHOD_SPECS) == expected_read_ids
    for mid in expected_read_ids:
        spec = rpc.read_method_spec(mid)
        assert spec is not None
        assert spec["tier"] == "host_observed_readonly"
        assert spec["refusal_meaning"]
        assert spec["timeout_meaning"]
    assert rpc.read_method_spec(rpc.METHOD_UI_SNAPSHOT)["option_tiers"] == {
        "ownership:foreground-v1": "host_initiated_guest_query",
        "processes:census-v1": "host_initiated_guest_query",
    }
    assert rpc.method_capability_tier(rpc.METHOD_GUEST_AGENT_REQUEST) == "guest_cooperative"
    assert rpc.method_capability_tier(rpc.METHOD_READ_MEMORY) == "dev_only"
    assert rpc.method_capability_tier(rpc.METHOD_SET_PREF) == "dev_only"


def test_in_scope_read_wrappers_roundtrip_wire_schemas():
    client_sock, server_sock = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)

    def server() -> None:
        try:
            # 1. UI_SNAPSHOT plain with nonce
            m, args = _read_request(server_sock)
            assert m == rpc.METHOD_UI_SNAPSHOT and args == [(rpc.RPC_TYPE_STRING, "n-1")]
            _send_string_reply(server_sock, json.dumps({"schemaVersion": 1, "nonce": "n-1", "windows": []}))

            # 2. VOLUME_LIST preserving cannot-measure
            m, args = _read_request(server_sock)
            assert m == rpc.METHOD_VOLUME_LIST and args == []
            _send_string_reply(
                server_sock,
                json.dumps(
                    {
                        "ok": True,
                        "driver_open": True,
                        "refnum": -96,
                        "window_refusals": 0,
                        "volumes": [
                            {
                                "path": "/tmp/w.img",
                                "drive": 4,
                                "read_only": False,
                                "installed": True,
                                "host_window": False,
                                "blocks": 4096,
                                "mount_state": "cannot-measure",
                                "volume_name": "",
                            }
                        ],
                    }
                ),
            )

            # 3. INPUT_CURSOR_POINT
            m, args = _read_request(server_sock)
            assert m == rpc.METHOD_INPUT_CURSOR_POINT and args == []
            _send_string_reply(server_sock, "640,480")

            # 4. GET_STATS
            m, args = _read_request(server_sock)
            assert m == rpc.METHOD_GET_STATS and args == []
            _send_string_reply(server_sock, "blocks=42 ready=true cpu_pct=5")

            # 5. GET_WINDOW_FRAME
            m, args = _read_request(server_sock)
            assert m == rpc.METHOD_GET_WINDOW_FRAME and args == []
            _send_string_reply(
                server_sock,
                json.dumps(
                    {
                        "x": 10,
                        "y": 20,
                        "width": 1024,
                        "height": 768,
                        "position_valid": True,
                        "fullscreen": False,
                    }
                ),
            )

            # 6. GET_VM_SLEEP
            m, args = _read_request(server_sock)
            assert m == rpc.METHOD_GET_VM_SLEEP and args == []
            _send_string_reply(server_sock, json.dumps({"sleeping": True}))

            # 7. GET_SNAPSHOT_STATUS
            m, args = _read_request(server_sock)
            assert m == rpc.METHOD_GET_SNAPSHOT_STATUS and args == []
            _send_string_reply(server_sock, json.dumps({"restoring": False, "restore_completed": True}))

            # 8. GET_SEAMLESS
            m, args = _read_request(server_sock)
            assert m == rpc.METHOD_GET_SEAMLESS and args == []
            _send_string_reply(server_sock, json.dumps({"seamless": False}))

            # 9. GET_MEDIA_CAPTURE
            m, args = _read_request(server_sock)
            assert m == rpc.METHOD_GET_MEDIA_CAPTURE and args == []
            _send_string_reply(
                server_sock,
                json.dumps(
                    {
                        "mic_enabled": True,
                        "mic_active": False,
                        "mic_device": "Built-in Mic",
                        "camera_enabled": False,
                        "camera_device": "",
                        "restart_required": False,
                    }
                ),
            )

            # 10. EXTFS_LIST_ROOTS
            m, args = _read_request(server_sock)
            assert m == rpc.METHOD_EXTFS_LIST_ROOTS and args == []
            _send_string_reply(
                server_sock,
                json.dumps({"mounted": True, "virtual_root": True, "primary": "", "roots": []}),
            )

            # 11. CONSOLE_FRAME
            m, args = _read_request(server_sock)
            assert m == rpc.METHOD_CONSOLE_FRAME and args == [
                (rpc.RPC_TYPE_UINT32, 3),
                (rpc.RPC_TYPE_STRING, "/tmp/frame.sock"),
            ]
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

            # 12. SUBSCRIBE_EVENTS + event stream
            m, args = _read_request(server_sock)
            assert m == rpc.METHOD_SUBSCRIBE_EVENTS and args == []
            server_sock.sendall(struct.pack("!i", rpc.RPC_MESSAGE_ACK))
            _send_string_reply(server_sock, json.dumps({"event": "guest_ready", "seq": 1, "ticks": 99}))
        finally:
            server_sock.close()

    t = threading.Thread(target=server)
    t.start()
    try:
        with rpc.RpcClient(client_sock) as client:
            snap = client.ui_snapshot(nonce="n-1")
            assert snap["nonce"] == "n-1"

            vlist = client.volume_list()
            assert vlist.driver_open is True
            assert len(vlist.volumes) == 1
            assert vlist.volumes[0].mount_state == "cannot-measure"
            assert vlist.volumes[0].mounted is False

            assert client.input_cursor_point() == (640, 480)
            assert "blocks=42" in client.get_stats()
            assert client.get_window_frame()["width"] == 1024
            assert client.get_vm_sleep() is True
            assert client.get_snapshot_status() == {"restoring": False, "restore_completed": True}
            assert client.get_seamless() is False
            assert client.get_media_capture()["mic_device"] == "Built-in Mic"
            assert client.extfs_list_roots()["mounted"] is True
            assert client.invoke_console_frame(3, "/tmp/frame.sock") == 1
            client.subscribe_events()
            assert client.read_event() == {"event": "guest_ready", "seq": 1, "ticks": 99}
    finally:
        t.join(timeout=2.0)


def test_ui_snapshot_unavailable_and_nonce_binding_refuse_explicitly():
    client_sock, server_sock = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)

    def server() -> None:
        try:
            # 1. snapshotStatus: UNAVAILABLE -> RpcUnavailableError (never empty list/dict)
            m, _ = _read_request(server_sock)
            assert m == rpc.METHOD_UI_SNAPSHOT
            _send_string_reply(
                server_sock,
                json.dumps(
                    {
                        "schemaVersion": 1,
                        "nonce": "req-unavail",
                        "snapshotStatus": "UNAVAILABLE",
                        "snapshotReason": "guest-read-refused",
                    }
                ),
            )
            # 2. Missing/mismatched nonce -> RpcRefusalError
            m2, _ = _read_request(server_sock)
            assert m2 == rpc.METHOD_UI_SNAPSHOT
            _send_string_reply(server_sock, json.dumps({"schemaVersion": 1, "nonce": "stale"}))
        finally:
            server_sock.close()

    t = threading.Thread(target=server)
    t.start()
    try:
        with rpc.RpcClient(client_sock) as client:
            with pytest.raises(rpc.RpcUnavailableError, match="guest-read-refused") as exc_info:
                client.ui_snapshot(nonce="req-unavail", processes="census-v1")
            assert isinstance(exc_info.value, rpc.RpcRefusalError)
            assert isinstance(exc_info.value, uidump.SnapshotUnavailable)
            assert exc_info.value.reason == "guest-read-refused"

            with pytest.raises(rpc.RpcRefusalError, match="nonce mismatch"):
                client.ui_snapshot(nonce="req-fresh")
    finally:
        t.join(timeout=2.0)


@pytest.mark.parametrize(
    "call",
    [
        lambda c: c.ui_snapshot(nonce="t1"),
        lambda c: c.volume_list(),
        lambda c: c.input_cursor_point(),
        lambda c: c.get_stats(),
        lambda c: c.get_window_frame(),
        lambda c: c.get_vm_sleep(),
        lambda c: c.get_snapshot_status(),
        lambda c: c.get_seamless(),
        lambda c: c.get_media_capture(),
        lambda c: c.extfs_list_roots(),
        lambda c: c.invoke_console_frame(1, "/tmp/frame.sock"),
    ],
)
def test_read_wrappers_raise_rpc_timeout_never_empty_success(call):
    client_sock, server_sock = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
    client_sock.settimeout(0.02)
    try:
        with rpc.RpcClient(client_sock) as client:
            with pytest.raises(rpc.RpcTimeoutError) as caught:
                call(client)
            assert isinstance(caught.value, TimeoutError)
            assert isinstance(caught.value, rpc.RpcError)
    finally:
        server_sock.close()


def test_read_wrappers_refuse_rpc_message_failure_and_malformed_fields():
    client_sock, server_sock = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)

    def server() -> None:
        try:
            # 1. RPC_MESSAGE_FAILURE on EXTFS_LIST_ROOTS
            _read_request(server_sock)
            server_sock.sendall(struct.pack("!i", rpc.RPC_MESSAGE_FAILURE))

            # 2. Empty ACK on GET_STATS -> RpcRefusalError
            _read_request(server_sock)
            server_sock.sendall(struct.pack("!i", rpc.RPC_MESSAGE_ACK))

            # 3. Missing boolean on GET_VM_SLEEP -> RpcRefusalError
            _read_request(server_sock)
            _send_string_reply(server_sock, "{}")

            # 4. unreadable on input_cursor_point -> RpcUnavailableError
            _read_request(server_sock)
            _send_string_reply(server_sock, "unreadable")

            # 5. VolumeList {} -> RpcRefusalError (never empty list)
            _read_request(server_sock)
            _send_string_reply(server_sock, "{}")

            # 6. VolumeList volumes=null -> RpcRefusalError
            _read_request(server_sock)
            _send_string_reply(
                server_sock,
                json.dumps({"driver_open": True, "refnum": -96, "window_refusals": 0, "volumes": None}),
            )

            # 7. read_event missing event/seq -> RpcRefusalError
            _read_request(server_sock)
            server_sock.sendall(struct.pack("!i", rpc.RPC_MESSAGE_ACK))
            _send_string_reply(server_sock, json.dumps({"seq": 1}))
            _send_string_reply(server_sock, json.dumps({"event": "guest_ready"}))
        finally:
            server_sock.close()

    t = threading.Thread(target=server)
    t.start()
    try:
        with rpc.RpcClient(client_sock) as client:
            with pytest.raises(rpc.RpcRefusalError, match="RPC_MESSAGE_FAILURE"):
                client.extfs_list_roots()
            with pytest.raises(rpc.RpcRefusalError, match="empty stats"):
                client.get_stats()
            with pytest.raises(rpc.RpcRefusalError, match="sleeping"):
                client.get_vm_sleep()
            with pytest.raises(rpc.RpcUnavailableError, match="unreadable"):
                client.input_cursor_point()
            with pytest.raises(rpc.RpcRefusalError, match="driver_open"):
                client.volume_list()
            with pytest.raises(rpc.RpcRefusalError, match="volumes"):
                client.volume_list()
            client.subscribe_events()
            with pytest.raises(rpc.RpcRefusalError, match="event"):
                client.read_event()
            with pytest.raises(rpc.RpcRefusalError, match="seq"):
                client.read_event()
    finally:
        t.join(timeout=2.0)


@pytest.mark.parametrize(
    "bad_payload",
    [
        "{}",
        json.dumps({"driver_open": True, "refnum": -96, "window_refusals": 0}),
        json.dumps({"driver_open": True, "refnum": -96, "window_refusals": 0, "volumes": None}),
        json.dumps({"driver_open": True, "refnum": -96, "window_refusals": 0, "volumes": ["bad"]}),
        json.dumps({"refnum": -96, "window_refusals": 0, "volumes": []}),
    ],
)
def test_volume_list_parse_fails_closed_on_missing_or_null_fields(bad_payload):
    with pytest.raises(rpc.RpcRefusalError):
        rpc.VolumeList.parse(bad_payload)
