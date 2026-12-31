#!/usr/bin/env python3
"""Offline unit tests for cooperative guest-agent RPC framing and fail-closed guards (#159)."""

from __future__ import annotations

import json
import socket
import struct
import threading
from typing import Any
import pytest

from sse2e import rpc


def _read_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError("unexpected EOF on RPC test socket")
        buf.extend(chunk)
    return bytes(buf)


def _read_request(sock: socket.socket) -> tuple[int, list[tuple[int, Any]]]:
    (start,) = struct.unpack("!i", _read_exact(sock, 4))
    assert start == rpc.RPC_MESSAGE_START
    (method,) = struct.unpack("!i", _read_exact(sock, 4))
    args: list[tuple[int, Any]] = []
    while True:
        (tag,) = struct.unpack("!i", _read_exact(sock, 4))
        if tag == rpc.RPC_MESSAGE_END:
            return method, args
        if tag == rpc.RPC_TYPE_STRING:
            (slen,) = struct.unpack("!i", _read_exact(sock, 4))
            args.append((tag, _read_exact(sock, slen).decode("utf-8")))
        else:
            raise AssertionError(f"unexpected RPC arg tag: {tag}")


def _send_string_reply(sock: socket.socket, payload: str) -> None:
    raw = payload.encode("utf-8")
    sock.sendall(struct.pack("!3i", rpc.RPC_MESSAGE_REPLY, rpc.RPC_TYPE_STRING, len(raw)))
    sock.sendall(raw)
    sock.sendall(struct.pack("!2i", rpc.RPC_MESSAGE_END, rpc.RPC_MESSAGE_ACK))


def test_guest_agent_method_id_and_capability_tier():
    assert rpc.METHOD_GUEST_AGENT_REQUEST == 75
    assert rpc._rpc_schema.RPC_METHOD_TIERS[rpc.METHOD_GUEST_AGENT_REQUEST] == "guest_cooperative"


def test_guest_agent_rpc_verbs_roundtrip_over_socketpair():
    client_sock, server_sock = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
    nonce = "0123456789abcdef0123456789abcdef"

    def server() -> None:
        try:
            # 1. open app
            m, args = _read_request(server_sock)
            assert m == rpc.METHOD_GUEST_AGENT_REQUEST
            req1 = json.loads(args[0][1])
            assert req1 == {
                "verb": "open",
                "nonce": nonce,
                "timeout_ms": 2000,
                "args": {"kind": "app", "name": "SimpleText", "creator": "ttxt"},
            }
            _send_string_reply(
                server_sock,
                json.dumps({
                    "ok": True,
                    "trust": "guest-cooperative",
                    "nonce": nonce,
                    "outcome": "ok",
                    "os_err": None,
                    "result": {"verb": "open"},
                    "detail": "ok",
                }),
            )

            # 2. open doc
            m, args = _read_request(server_sock)
            assert m == rpc.METHOD_GUEST_AGENT_REQUEST
            req2 = json.loads(args[0][1])
            assert req2 == {
                "verb": "open",
                "args": {"kind": "doc", "hfs_path": "Macintosh HD:ReadMe", "app_creator": "ttxt"},
            }
            _send_string_reply(
                server_sock,
                json.dumps({
                    "ok": True,
                    "trust": "guest-cooperative",
                    "nonce": nonce,
                    "outcome": "ok",
                    "os_err": None,
                    "result": {"verb": "open"},
                    "detail": "ok",
                }),
            )

            # 3. activate
            m, args = _read_request(server_sock)
            assert m == rpc.METHOD_GUEST_AGENT_REQUEST
            assert json.loads(args[0][1]) == {
                "verb": "activate",
                "args": {"name": "Finder", "creator": "MACS"},
            }
            _send_string_reply(
                server_sock,
                json.dumps({
                    "ok": True,
                    "trust": "guest-cooperative",
                    "nonce": nonce,
                    "outcome": "ok",
                    "os_err": None,
                    "result": {"verb": "activate"},
                    "detail": "ok",
                }),
            )

            # 4. list_finder_windows
            m, args = _read_request(server_sock)
            assert m == rpc.METHOD_GUEST_AGENT_REQUEST
            assert json.loads(args[0][1]) == {
                "verb": "list_finder_windows",
                "args": {"max_windows": 8},
            }
            _send_string_reply(
                server_sock,
                json.dumps({
                    "ok": True,
                    "trust": "guest-cooperative",
                    "nonce": nonce,
                    "outcome": "ok",
                    "os_err": None,
                    "result": {
                        "windows": [
                            {
                                "index": 1,
                                "visible": True,
                                "bounds": {"top": 44, "left": 20, "bottom": 300, "right": 420},
                                "name": "Macintosh HD",
                            }
                        ],
                        "count": 1,
                        "truncated": False,
                    },
                    "detail": "ok",
                }),
            )

            # 5. quit returning guest-error(-1712)
            m, args = _read_request(server_sock)
            assert m == rpc.METHOD_GUEST_AGENT_REQUEST
            assert json.loads(args[0][1]) == {
                "verb": "quit",
                "args": {"name": "SimpleText", "creator": "ttxt"},
            }
            _send_string_reply(
                server_sock,
                json.dumps({
                    "ok": False,
                    "trust": "guest-cooperative",
                    "nonce": nonce,
                    "outcome": "guest-error",
                    "os_err": -1712,
                    "result": None,
                    "detail": "guest-error(-1712)",
                }),
            )
        finally:
            server_sock.close()

    t = threading.Thread(target=server)
    t.start()
    try:
        with rpc.RpcClient(client_sock) as client:
            r1 = client.guest_agent_open_app(
                name="SimpleText", creator="ttxt", nonce=nonce, timeout_ms=2000
            )
            assert r1.ok is True
            assert r1.trust == rpc.GUEST_AGENT_TRUST
            assert r1.cooperative_only is True
            assert r1.outcome == "ok"

            r2 = client.guest_agent_open_doc("Macintosh HD:ReadMe", app_creator="ttxt")
            assert r2.ok is True and r2.outcome == "ok"

            r3 = client.guest_agent_activate(name="Finder", creator="MACS")
            assert r3.ok is True and r3.outcome == "ok"

            r4 = client.guest_agent_list_finder_windows(max_windows=8)
            assert r4.ok is True
            assert r4.result is not None
            assert r4.result["count"] == 1
            assert r4.result["windows"][0]["name"] == "Macintosh HD"

            r5 = client.guest_agent_quit(name="SimpleText", creator="ttxt")
            assert r5.ok is False
            assert r5.outcome == "guest-error"
            assert r5.os_err == -1712
    finally:
        t.join(timeout=2.0)


@pytest.mark.parametrize("outcome", ["agent-absent", "agent-busy", "timeout", "refused", "stale-session", "interrupted"])
def test_guest_agent_structured_negative_outcomes_preserve_cooperative_trust(outcome):
    raw = json.dumps({
        "ok": False,
        "trust": "guest-cooperative",
        "nonce": "",
        "outcome": outcome,
        "os_err": None,
        "result": None,
        "detail": outcome,
    })
    reply = rpc.GuestAgentReply.parse(raw)
    assert reply.ok is False
    assert reply.outcome == outcome
    assert reply.trust == "guest-cooperative"
    with pytest.raises(rpc.RpcRefusalError, match="guest-cooperative"):
        reply.as_host_verdict()
    with pytest.raises(rpc.RpcRefusalError, match="guest-cooperative"):
        rpc.require_host_observed_verdict(reply)
    with pytest.raises(rpc.RpcRefusalError, match="guest-cooperative"):
        rpc.require_host_observed_verdict(json.loads(raw))


@pytest.mark.parametrize(
    "bad_payload",
    [
        "",
        "{",
        "[]",
        json.dumps({"ok": True, "trust": "host-verdict", "outcome": "ok"}),
        json.dumps({"ok": True, "trust": "guest-cooperative", "outcome": "unknown"}),
        json.dumps({"ok": "yes", "trust": "guest-cooperative", "outcome": "ok"}),
        json.dumps({"ok": True, "trust": "guest-cooperative", "outcome": "ok", "os_err": True}),
    ],
)
def test_guest_agent_reply_parse_fails_closed_on_malformed_or_forged_trust(bad_payload):
    with pytest.raises(rpc.RpcRefusalError):
        rpc.GuestAgentReply.parse(bad_payload)


def test_guest_agent_request_maps_wire_failure_and_timeout():
    client_sock, server_sock = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
    server_sock.sendall(struct.pack("!i", rpc.RPC_MESSAGE_FAILURE))
    with rpc.RpcClient(client_sock) as client:
        with pytest.raises(rpc.RpcRefusalError, match="RPC_MESSAGE_FAILURE"):
            client.guest_agent_list_finder_windows()
    server_sock.close()

    c2, s2 = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
    c2.settimeout(0.02)
    try:
        with rpc.RpcClient(c2) as client:
            with pytest.raises(rpc.RpcTimeoutError):
                client.guest_agent_open_app(name="SimpleText")
    finally:
        s2.close()


def test_guest_agent_request_extends_default_socket_timeout_for_bridge_wait():
    import time

    c_sock, s_sock = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
    c_sock.settimeout(0.5)

    def slow_server() -> None:
        m, args = _read_request(s_sock)
        assert m == rpc.METHOD_GUEST_AGENT_REQUEST
        assert json.loads(args[0][1])["timeout_ms"] == 2500
        time.sleep(0.65)
        _send_string_reply(
            s_sock,
            json.dumps({
                "ok": True,
                "trust": "guest-cooperative",
                "nonce": "0123456789abcdef0123456789abcdef",
                "outcome": "ok",
                "os_err": None,
                "result": {"windows": [], "count": 0, "truncated": False},
                "detail": "ok",
            }),
        )

    t = threading.Thread(target=slow_server, daemon=True)
    t.start()
    try:
        with rpc.RpcClient(c_sock) as client:
            reply = client.guest_agent_list_finder_windows(timeout_ms=2500)
            assert reply.ok is True
            assert c_sock.gettimeout() == pytest.approx(0.5)
    finally:
        s_sock.close()
        t.join(timeout=2.0)


def test_finder_selection_typed_and_cooperative(monkeypatch):
    def send(self, verb, *, nonce, timeout_ms):
        assert verb == "get_finder_selection" and nonce and timeout_ms == 500
        return rpc.GuestAgentReply(True, rpc.GUEST_AGENT_TRUST, nonce, "ok", 0, {
            "selection": [{"vRefNum": -2, "parID": p, "name": "Twin"} for p in (17, 21)],
            "count": 2, "truncated": False,
        }, "ok")

    monkeypatch.setattr(rpc.RpcClient, "guest_agent_request", send)
    sample = object.__new__(rpc.RpcClient).guest_agent_get_finder_selection(timeout_ms=500)
    assert sample.status == "complete" and sample.items[0] != sample.items[1]
    for obj in (sample, *sample.items):
        with pytest.raises(rpc.RpcRefusalError):
            rpc.require_host_observed_verdict(obj)


def test_finder_selection_empty_partial_or_unknown():
    data = {"selection": [], "count": 0, "truncated": False}
    reply = rpc.GuestAgentReply(True, rpc.GUEST_AGENT_TRUST, "trial", "ok", 0, data, "ok")
    parse = rpc.FinderSelection.from_reply
    assert parse(reply, "trial").status == "empty"
    data["truncated"] = True
    assert parse(reply, "trial").status == "partial"
    with pytest.raises(rpc.RpcRefusalError):
        parse(reply, "stale")
    for patch in ({"count": False}, {"count": 1}, {"truncated": 1},
                  {"selection": [{"vRefNum": True, "parID": 3, "name": "Twin"}], "count": 1}):
        data.update(selection=[], count=0, truncated=False)
        data.update(patch)
        with pytest.raises(rpc.RpcRefusalError):
            parse(reply, "trial")
    for outcome in rpc.GUEST_AGENT_OUTCOMES - {"ok"}:
        err = -50 if outcome == "guest-error" else None
        failed = rpc.GuestAgentReply(False, rpc.GUEST_AGENT_TRUST, "trial", outcome, err, None, "")
        sample = parse(failed, "trial")
        assert sample.items is None and sample.os_err == err
        assert sample.status == ("error" if err else "unavailable")


def test_guest_agent_run_script_roundtrip_and_default_timeout_over_socketpair():
    c_sock, s_sock = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
    c_sock.settimeout(0.5)
    nonce = "fedcba9876543210fedcba9876543210"
    observed_timeouts: list[float | None] = []

    def server() -> None:
        try:
            # 1. Default timeout_ms=None extends socket timeout using 10s default + 5s grace (15.0s).
            m, args = _read_request(s_sock)
            assert m == rpc.METHOD_GUEST_AGENT_REQUEST
            observed_timeouts.append(c_sock.gettimeout())
            req1 = json.loads(args[0][1])
            assert req1 == {
                "verb": "run_script",
                "nonce": nonce,
                "args": {"script": 'return "hello"'},
            }
            _send_string_reply(
                s_sock,
                json.dumps({
                    "ok": True,
                    "trust": "guest-cooperative",
                    "nonce": nonce,
                    "outcome": "ok",
                    "os_err": 0,
                    "started": True,
                    "stopped": True,
                    "result": {
                        "stage": "ok",
                        "error_number": 0,
                        "truncated": False,
                        "blocked": False,
                        "text": '"hello"',
                    },
                    "detail": "ok",
                }),
            )

            # 2. Explicit timeout_ms is forwarded and extends socket timeout accordingly (25.0s).
            m, args = _read_request(s_sock)
            assert m == rpc.METHOD_GUEST_AGENT_REQUEST
            observed_timeouts.append(c_sock.gettimeout())
            req2 = json.loads(args[0][1])
            assert req2 == {
                "verb": "run_script",
                "timeout_ms": 20000,
                "args": {"script": "error number -1728"},
            }
            _send_string_reply(
                s_sock,
                json.dumps({
                    "ok": True,
                    "trust": "guest-cooperative",
                    "nonce": nonce,
                    "outcome": "ok",
                    "os_err": 0,
                    "started": True,
                    "stopped": True,
                    "result": {
                        "stage": "run",
                        "error_number": -1728,
                        "truncated": False,
                        "blocked": False,
                        "text": "Can't get that.",
                    },
                    "detail": "ok",
                }),
            )
        finally:
            s_sock.close()

    t = threading.Thread(target=server, daemon=True)
    t.start()
    try:
        with rpc.RpcClient(c_sock) as client:
            r1 = client.guest_agent_run_script('return "hello"', nonce=nonce)
            assert r1.ok is True
            assert r1.outcome == "ok"
            assert r1.started is True
            assert r1.stopped is True
            assert r1.result == {
                "stage": "ok",
                "error_number": 0,
                "truncated": False,
                "blocked": False,
                "text": '"hello"',
            }
            assert c_sock.gettimeout() == pytest.approx(0.5)

            r2 = client.guest_agent_run_script("error number -1728", timeout_ms=20000)
            assert r2.ok is True
            assert r2.result["stage"] == "run"
            assert r2.result["error_number"] == -1728
            assert c_sock.gettimeout() == pytest.approx(0.5)
    finally:
        t.join(timeout=2.0)

    assert observed_timeouts == [pytest.approx(15.0), pytest.approx(25.0)]
