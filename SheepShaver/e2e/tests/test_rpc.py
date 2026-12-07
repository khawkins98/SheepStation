import socket
import struct
import threading

from sse2e.rpc import (
    METHOD_MOUSE_GRAB,
    METHOD_GET_STATS,
    RPC_MESSAGE_ACK,
    RPC_MESSAGE_END,
    RPC_MESSAGE_REPLY,
    RPC_MESSAGE_START,
    RPC_TYPE_INT32,
    RPC_TYPE_STRING,
    RpcClient,
    socket_path_from_log,
)


def test_invoke_int32_sends_legacy_frame_and_waits_for_ack():
    client_stream, server_stream = socket.socketpair()
    received: list[bytes] = []

    def server() -> None:
        try:
            frame = bytearray()
            while len(frame) < 20:
                frame.extend(server_stream.recv(20 - len(frame)))
            received.append(bytes(frame))
            server_stream.sendall(struct.pack("!i", RPC_MESSAGE_ACK))
        finally:
            server_stream.close()

    thread = threading.Thread(target=server)
    thread.start()
    try:
        with RpcClient(client_stream) as client:
            client.invoke_int32(METHOD_MOUSE_GRAB, 1)
    finally:
        thread.join(timeout=2.0)

    assert struct.unpack("!5i", received[0]) == (
        RPC_MESSAGE_START,
        METHOD_MOUSE_GRAB,
        RPC_TYPE_INT32,
        1,
        RPC_MESSAGE_END,
    )


def test_socket_path_comes_from_exact_run_log():
    text = "noise\n[RPC] C2.0 server listening at /tmp/sheepshaver-1234\nmore\n"
    assert socket_path_from_log(text) is not None
    assert str(socket_path_from_log(text)) == "/tmp/sheepshaver-1234"
    assert socket_path_from_log("[RPC] server absent\n") is None


def test_invoke_get_string_decodes_legacy_reply_and_ack():
    client_stream, server_stream = socket.socketpair()
    received: list[bytes] = []
    value = b"blocks=12 profile_state=active profile_epoch=3"

    def server() -> None:
        try:
            frame = bytearray()
            while len(frame) < 12:
                frame.extend(server_stream.recv(12 - len(frame)))
            received.append(bytes(frame))
            server_stream.sendall(
                struct.pack("!3i", RPC_MESSAGE_REPLY, RPC_TYPE_STRING, len(value))
                + value
                + struct.pack("!2i", RPC_MESSAGE_END, RPC_MESSAGE_ACK)
            )
        finally:
            server_stream.close()

    thread = threading.Thread(target=server)
    thread.start()
    try:
        with RpcClient(client_stream) as client:
            assert client.invoke_get_string(METHOD_GET_STATS) == value.decode()
    finally:
        thread.join(timeout=2.0)

    assert struct.unpack("!3i", received[0]) == (
        RPC_MESSAGE_START,
        METHOD_GET_STATS,
        RPC_MESSAGE_END,
    )


def test_ui_snapshot_options_and_wire_compat(monkeypatch):
    import json
    import pytest
    from sse2e.rpc import METHOD_UI_SNAPSHOT

    stream_a, stream_b = socket.socketpair()
    stream_b.close()
    sent_args: list[str | None] = []

    def fake_invoke(self, method_id: int, arg: str | None = None) -> str:
        assert method_id == METHOD_UI_SNAPSHOT
        sent_args.append(arg)
        echo_nonce = "rpc-1"
        if arg and arg.startswith("{"):
            parsed = json.loads(arg)
            echo_nonce = parsed.get("nonce", "rpc-auto")
        elif arg:
            echo_nonce = arg
        return json.dumps({"schemaVersion": 1, "nonce": echo_nonce, "windows": []})

    monkeypatch.setattr(RpcClient, "invoke_optional_string_get_string", fake_invoke)

    with RpcClient(stream_a) as client:
        assert client.ui_snapshot()["nonce"] == "rpc-1"
        assert client.ui_snapshot("plain-1")["nonce"] == "plain-1"
        cens = client.ui_snapshot(nonce="cen-1", processes="census-v1")
        assert cens["nonce"] == "cen-1"
        fg = client.ui_snapshot(
            nonce="fg-1",
            ownership="foreground-v1",
            dialog_text="static-v1",
            contract_phase="wp3-stage1-v1",
            backends=["A"],
            screenshot=False,
        )
        assert fg["nonce"] == "fg-1"

        with pytest.raises(ValueError, match="processes and ownership"):
            client.ui_snapshot(nonce="bad", processes="census-v1", ownership="foreground-v1")
        with pytest.raises(ValueError, match="require ownership"):
            client.ui_snapshot(nonce="bad", dialog_text="static-v1")

    assert sent_args[0] is None
    assert sent_args[1] == "plain-1"
    assert json.loads(sent_args[2]) == {"nonce": "cen-1", "processes": "census-v1"}
    assert json.loads(sent_args[3]) == {
        "nonce": "fg-1",
        "ownership": "foreground-v1",
        "dialogText": "static-v1",
        "contractPhase": "wp3-stage1-v1",
        "backends": ["A"],
        "screenshot": False,
    }
