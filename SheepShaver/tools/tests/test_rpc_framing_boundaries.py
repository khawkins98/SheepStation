#!/usr/bin/env python3
"""Offline binary RPC framing tests: byte-boundary splits, coalescing, CR/LF/NUL, and EOF.

Exercises the real ``sse2e.rpc.RpcClient`` over Unix-domain ``socketpair`` streams:
1. Splits a small binary-rich string reply containing CR (0x0d), LF (0x0a),
   CRLF, and NUL (0x00) bytes at EVERY single byte boundary (1..len-1) plus
   1-byte-at-a-time drip, requiring exact byte-for-byte preservation.
2. Coalesces multiple complete replies (including empty, CR/LF/NUL, and JSON
   event replies) into a single ``sendall()`` write, requiring exact sequential
   framing with zero bleed or truncation.
3. Sends EOF (``SHUT_WR``) at EVERY single byte boundary (0..len-1) of a small
   reply, requiring ``RpcError`` on every truncated frame (never hang or
   partial return).
4. Runs 4 explicit negative-control mutations against ``RpcClient`` to prove
   each assertion catches a broken framing implementation.
"""
from __future__ import annotations

import json
import select
import socket
import struct
import sys
import threading
import time
import unittest
from pathlib import Path

E2E_DIR = Path(__file__).resolve().parents[2] / "e2e"
if str(E2E_DIR) not in sys.path:
    sys.path.insert(0, str(E2E_DIR))

from sse2e import rpc as rpc_mod  # noqa: E402
from sse2e.rpc import (  # noqa: E402
    METHOD_GET_STATS,
    METHOD_SUBSCRIBE_EVENTS,
    RPC_MESSAGE_ACK,
    RPC_MESSAGE_END,
    RPC_MESSAGE_REPLY,
    RPC_MESSAGE_START,
    RPC_TYPE_STRING,
    RpcClient,
    RpcError,
)


BINARY_PAYLOAD = b"A\rB\nC\x00D\r\nE"
BINARY_EXPECTED = BINARY_PAYLOAD.decode("utf-8")


def pack_string_reply(payload: bytes) -> bytes:
    return (
        struct.pack("!3i", RPC_MESSAGE_REPLY, RPC_TYPE_STRING, len(payload))
        + payload
        + struct.pack("!2i", RPC_MESSAGE_END, RPC_MESSAGE_ACK)
    )


def drain_get_string_request(conn: socket.socket) -> tuple[int, int, int]:
    chunks = bytearray()
    while len(chunks) < 12:
        data = conn.recv(12 - len(chunks))
        if not data:
            raise EOFError(f"request truncated at {len(chunks)} bytes")
        chunks.extend(data)
    return struct.unpack("!3i", chunks)


def make_pair() -> tuple[socket.socket, socket.socket]:
    client_sock, server_sock = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
    client_sock.settimeout(2.0)
    server_sock.settimeout(2.0)
    return client_sock, server_sock


def wait_until_drained(sock: socket.socket, timeout: float = 2.0) -> None:
    """Wait until ``sock`` has no unread bytes, i.e. its owner consumed every one sent so far.

    A fixed delay between two sends does not guarantee two reads: on a loaded
    runner both halves can be queued before the client reads, the split
    disappears, and the single-recv mutant passes. Only the client reads
    ``sock``; ``select`` here just observes the queue.
    """
    deadline = time.monotonic() + timeout
    while select.select([sock], [], [], 0)[0]:
        if time.monotonic() > deadline:
            raise TimeoutError("client did not read the bytes already sent")
        time.sleep(0.0001)


class TestRpcFramingBoundaries(unittest.TestCase):
    def _run_split_case(self, client_cls: type[RpcClient], frame: bytes, split: int) -> str:
        c_sock, s_sock = make_pair()
        errors: list[BaseException] = []

        def server() -> None:
            try:
                req = drain_get_string_request(s_sock)
                self.assertEqual(req, (RPC_MESSAGE_START, METHOD_GET_STATS, RPC_MESSAGE_END))
                s_sock.sendall(frame[:split])
                wait_until_drained(c_sock)
                s_sock.sendall(frame[split:])
            except BaseException as exc:  # pragma: no cover - surfaced by assert
                errors.append(exc)
            finally:
                s_sock.close()

        t = threading.Thread(target=server, daemon=True)
        t.start()
        try:
            with client_cls(c_sock) as client:
                return client.invoke_get_string(METHOD_GET_STATS)
        finally:
            t.join(timeout=2.0)
            if errors:
                raise errors[0]

    def _run_drip_case(self, client_cls: type[RpcClient], frame: bytes) -> str:
        c_sock, s_sock = make_pair()
        errors: list[BaseException] = []

        def server() -> None:
            try:
                drain_get_string_request(s_sock)
                for idx in range(len(frame)):
                    if idx:
                        # Before each send, not after the last one: the client
                        # may close its socket once it has the whole frame.
                        wait_until_drained(c_sock)
                    s_sock.sendall(frame[idx : idx + 1])
            except BaseException as exc:
                errors.append(exc)
            finally:
                s_sock.close()

        t = threading.Thread(target=server, daemon=True)
        t.start()
        try:
            with client_cls(c_sock) as client:
                return client.invoke_get_string(METHOD_GET_STATS)
        finally:
            t.join(timeout=2.0)
            if errors:
                raise errors[0]

    def _run_coalesced_case(
        self, client_cls: type[RpcClient], payloads: list[bytes]
    ) -> list[str]:
        c_sock, s_sock = make_pair()
        errors: list[BaseException] = []
        blob = b"".join(pack_string_reply(p) for p in payloads)

        def server() -> None:
            try:
                for idx in range(len(payloads)):
                    drain_get_string_request(s_sock)
                    if idx == 0:
                        # Deliver every reply back-to-back in one write.
                        s_sock.sendall(blob)
            except BaseException as exc:
                errors.append(exc)
            finally:
                s_sock.close()

        t = threading.Thread(target=server, daemon=True)
        t.start()
        try:
            with client_cls(c_sock) as client:
                return [client.invoke_get_string(METHOD_GET_STATS) for _ in payloads]
        finally:
            t.join(timeout=2.0)
            if errors:
                raise errors[0]

    def _run_eof_case(self, client_cls: type[RpcClient], frame: bytes, cutoff: int) -> str:
        c_sock, s_sock = make_pair()
        errors: list[BaseException] = []

        def server() -> None:
            try:
                drain_get_string_request(s_sock)
                if cutoff > 0:
                    s_sock.sendall(frame[:cutoff])
                s_sock.shutdown(socket.SHUT_WR)
            except BaseException as exc:
                errors.append(exc)
            finally:
                s_sock.close()

        t = threading.Thread(target=server, daemon=True)
        t.start()
        try:
            with client_cls(c_sock) as client:
                return client.invoke_get_string(METHOD_GET_STATS)
        finally:
            t.join(timeout=2.0)
            if errors:
                raise errors[0]

    def test_split_at_every_single_byte_boundary_preserves_cr_lf_nul(self) -> None:
        frame = pack_string_reply(BINARY_PAYLOAD)
        self.assertEqual(len(frame), 30)
        for split in range(1, len(frame)):
            with self.subTest(split=split):
                got = self._run_split_case(RpcClient, frame, split)
                self.assertEqual(got, BINARY_EXPECTED)
                self.assertEqual(got.encode("utf-8"), BINARY_PAYLOAD)

        # Also drip 1 byte at a time across the entire frame.
        got_drip = self._run_drip_case(RpcClient, frame)
        self.assertEqual(got_drip.encode("utf-8"), BINARY_PAYLOAD)

    def test_coalesced_back_to_back_responses_preserve_order_and_bytes(self) -> None:
        payloads = [
            b"",
            b"one\r\x00\ntwo",
            b"three\r\n\x00four",
            BINARY_PAYLOAD,
        ]
        got = self._run_coalesced_case(RpcClient, payloads)
        self.assertEqual([item.encode("utf-8") for item in got], payloads)

        # Coalesced reverse-pushed ConsoleEvent JSON frames on read_event().
        c_sock, s_sock = make_pair()
        events = [
            {"event": "log", "seq": 1, "msg": "line1\r\nline2\x00end"},
            {"event": "log", "seq": 2, "msg": "after\rnext\n"},
        ]
        blob = b"".join(pack_string_reply(json.dumps(ev).encode("utf-8")) for ev in events)
        try:
            s_sock.sendall(blob)
            s_sock.shutdown(socket.SHUT_WR)
            with RpcClient(c_sock) as client:
                self.assertEqual(client.read_event(), events[0])
                self.assertEqual(client.read_event(), events[1])
                with self.assertRaises(RpcError):
                    client.read_event()
        finally:
            s_sock.close()

    def test_eof_at_every_single_byte_boundary_raises_rpc_error(self) -> None:
        frame = pack_string_reply(BINARY_PAYLOAD)
        for cutoff in range(len(frame)):
            with self.subTest(cutoff=cutoff):
                with self.assertRaises(RpcError):
                    self._run_eof_case(RpcClient, frame, cutoff)

    def test_negative_controls_catch_framing_mutants(self) -> None:
        frame = pack_string_reply(BINARY_PAYLOAD)

        # Mutant 1: single recv() without looping fails on split payload boundary
        # (either returning a short payload or desynchronising END/ACK framing).
        class SingleRecvClient(RpcClient):
            def _recv_exact(self, size: int) -> bytes:
                return self._stream.recv(size)

        with self.assertRaises((AssertionError, RpcError)):
            got_single = self._run_split_case(SingleRecvClient, frame, 15)
            self.assertEqual(got_single.encode("utf-8"), BINARY_PAYLOAD)

        # Mutant 2: stripping CR/LF/NUL breaks binary byte preservation.
        class StripControlBytesClient(RpcClient):
            def _recv_reply_string(self, method: int) -> str:
                raw = super()._recv_reply_string(method)
                return raw.replace("\r", "").replace("\n", "").replace("\x00", "")

        got_stripped = self._run_split_case(StripControlBytesClient, frame, 12)
        self.assertNotEqual(
            got_stripped.encode("utf-8"),
            BINARY_PAYLOAD,
            "strip-control-bytes mutant unexpectedly passed",
        )

        # Mutant 3: ignoring EOF inside _recv_exact returns truncated bytes instead of raising.
        class IgnoreEofClient(RpcClient):
            def _recv_exact(self, size: int) -> bytes:
                chunks = bytearray()
                while len(chunks) < size:
                    chunk = self._stream.recv(size - len(chunks))
                    if not chunk:
                        break
                    chunks.extend(chunk)
                return bytes(chunks)

        c_sock, s_sock = make_pair()
        try:
            s_sock.sendall(BINARY_PAYLOAD[:4])
            s_sock.shutdown(socket.SHUT_WR)
            with IgnoreEofClient(c_sock) as mut:
                truncated = mut._recv_exact(len(BINARY_PAYLOAD))
            self.assertNotEqual(truncated, BINARY_PAYLOAD)
            self.assertEqual(truncated, BINARY_PAYLOAD[:4])
        finally:
            s_sock.close()

        c_sock2, s_sock2 = make_pair()
        try:
            s_sock2.sendall(BINARY_PAYLOAD[:4])
            s_sock2.shutdown(socket.SHUT_WR)
            with RpcClient(c_sock2) as real:
                with self.assertRaises(RpcError):
                    real._recv_exact(len(BINARY_PAYLOAD))
        finally:
            s_sock2.close()

        # Mutant 4: draining trailing bytes after first reply destroys coalesced second reply.
        class DiscardCoalescedClient(RpcClient):
            def _recv_reply_string(self, method: int) -> str:
                out = super()._recv_reply_string(method)
                prev = self._stream.gettimeout()
                self._stream.setblocking(False)
                try:
                    while True:
                        if not self._stream.recv(4096):
                            break
                except BlockingIOError:
                    pass
                finally:
                    self._stream.settimeout(prev)
                return out

        with self.assertRaises(RpcError):
            self._run_coalesced_case(DiscardCoalescedClient, [b"first\r\n", b"second\x00"])

        # Sanity: ensure real module symbol still points to unmutated RpcClient.
        self.assertIs(rpc_mod.RpcClient, RpcClient)
        self.assertEqual(METHOD_SUBSCRIBE_EVENTS, 48)


if __name__ == "__main__":
    unittest.main()
