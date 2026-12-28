"""Synthetic socket controls for the private, developer-only diagnostic transport."""

import struct
from types import SimpleNamespace

import pytest

from sse2e import rpc, session


def words(*values):
    return struct.pack(f"!{len(values)}i", *values)


def reply(data):
    return (words(-3003, -2005, -2000, len(data)) + data + words(-3001, -3002))


class Stream:
    def __init__(self, response=b""):
        self.response = response
        self.timeout = 2.0
        self.sent = []
        self.closed = False

    def sendall(self, request):
        assert not self.closed
        self.sent.append(request)

    def recv(self, count):
        assert not self.closed
        count = min(count, 3)
        chunk, self.response = self.response[:count], self.response[count:]
        return chunk

    def close(self):
        self.closed = True

    def gettimeout(self):
        return self.timeout

    def settimeout(self, value):
        self.timeout = value


@pytest.fixture(autouse=True)
def clock(monkeypatch):
    monkeypatch.setattr(rpc, "time", SimpleNamespace(monotonic=lambda: 1.0))


def test_exact_read_high_address_and_lease_wrapper():
    payload = bytes(range(256)) * 4
    sock = Stream(reply(payload))
    actions = []

    def action(callback):
        actions.append("before")
        value = callback()
        actions.append("after")
        return value

    client = session.LeaseBoundClient(SimpleNamespace(action=action), rpc.RpcClient(sock))
    assert client.diagnostic_read(0xfffffc00, 1024, deadline=2) == payload
    assert actions == ["before", "after"]
    assert sock.sent == [words(-3000, 15, -2003, -1024, -2003, 1024, -3001)]
    assert not sock.response and not sock.closed and sock.timeout == 2.0


@pytest.mark.parametrize("address,length", [
    (-1, 1), (0x100000000, 1), (0xffffffff, 2), (0, 0), (0, -1), (0, 1025),
    (True, 1), (1, True), (1.0, 1), (1, 1.0),
])
def test_bad_span_never_sent(address, length):
    sock = Stream()
    with pytest.raises(ValueError):
        rpc.RpcClient(sock).diagnostic_read(address, length, deadline=2)
    assert not sock.sent and not sock.closed


def test_empty_refusal_consumes_ack_and_preserves_next_call():
    sock = Stream(words(-3003, -3001, -3002) + reply(b"X"))
    client = rpc.RpcClient(sock)
    with pytest.raises(rpc.RpcUnavailableError) as refused:
        client.diagnostic_read(0, 1, deadline=2)
    assert refused.value.method == 15
    assert client.diagnostic_read(0xffffffff, 1, deadline=2) == b"X"
    assert not sock.closed and not sock.response


@pytest.mark.parametrize("response", [
    words(-3004), words(-3002), words(-3003, -3001, -3004),
    words(-3003, -2005, -2003, 6), words(-3003, -2005, -2000, -1),
    reply(b""), reply(b"short"), reply(b"longer!"),
    reply(b"SECRET")[:-10], reply(b"SECRET")[:-8] + words(-3002),
    reply(b"SECRET")[:-4], reply(b"SECRET")[:-4] + words(-3004),
])
def test_malformed_or_disabled_closes_without_payload_disclosure(response):
    sock = Stream(response)
    with pytest.raises(rpc.RpcRefusalError) as exc:
        rpc.RpcClient(sock).diagnostic_read(0, 6, deadline=2)
    assert sock.closed and "SECRET" not in str(exc.value)


@pytest.mark.parametrize("deadline", [0.9, 1, float("inf"), float("nan"), True])
def test_bad_deadline_never_touches_stream(deadline):
    sock = Stream()
    with pytest.raises((rpc.RpcTimeoutError, ValueError)):
        rpc.RpcClient(sock).diagnostic_read(0, 1, deadline=deadline)
    assert not sock.sent and not sock.closed and sock.timeout == 2


def test_fragmented_reply_cannot_reset_deadline(monkeypatch):
    ticks = iter([1.0, 1.2, 1.4, 1.6, 2.0])
    monkeypatch.setattr(rpc.time, "monotonic", lambda: next(ticks))
    sock = Stream(reply(b"X"))
    with pytest.raises(rpc.RpcTimeoutError):
        rpc.RpcClient(sock).diagnostic_read(0, 1, deadline=2)
    assert sock.closed and sock.timeout == pytest.approx(0.4)


def test_deadline_after_complete_ack_still_rejects_late_bytes(monkeypatch):
    sock = Stream(reply(b"X"))
    monkeypatch.setattr(rpc.time, "monotonic", lambda: 1.0 if sock.response else 2.0)
    with pytest.raises(rpc.RpcTimeoutError):
        rpc.RpcClient(sock).diagnostic_read(0, 1, deadline=2)
    assert not sock.closed and sock.timeout == 2


@pytest.mark.parametrize("failure", [TimeoutError, OSError])
def test_transport_error_never_echoes_payload(failure):
    class Broken(Stream):
        def recv(self, count):
            raise failure("SECRET")

    sock = Broken()
    with pytest.raises(rpc.RpcTimeoutError if failure is TimeoutError else rpc.RpcError) as exc:
        rpc.RpcClient(sock).diagnostic_read(0, 1, deadline=2)
    assert sock.closed and "SECRET" not in str(exc.value)


def test_capability_requires_typed_zero_and_preserves_next_read():
    sock = Stream(reply(b"") + reply(b"X"))
    client = rpc.RpcClient(sock)
    assert client.require_diagnostic_memory(deadline=2) is None
    assert sock.sent == [words(-3000, 15, -2003, 0, -2003, 0, -3001)]
    assert not sock.closed and sock.timeout == 2
    assert client.diagnostic_read(1, 1, deadline=2) == b"X"
    assert not sock.response


@pytest.mark.parametrize("response", [
    b"", words(-3004), words(-3002), words(-3003, -3001, -3002),
    words(-3003, -2005, -2003, 0, -3001, -3002),
    words(-3003, -2005, -2000, -1), reply(b"SECRET"),
    reply(b"")[:-8] + words(-3002), reply(b"")[:-1], reply(b"")[:-4] + words(-3004),
])
def test_capability_cannot_accept_refusal_or_malformed_frame(response):
    sock = Stream(response)
    with pytest.raises(rpc.RpcError) as exc:
        rpc.RpcClient(sock).require_diagnostic_memory(deadline=2)
    assert "SECRET" not in str(exc.value)
    assert len(sock.sent) == 1
    if isinstance(exc.value, rpc.RpcUnavailableError):
        assert exc.value.method == 15 and not sock.response
    else:
        assert sock.closed


def test_capability_deadline_includes_ack(monkeypatch):
    sock = Stream(reply(b""))
    monkeypatch.setattr(rpc.time, "monotonic", lambda: 1.0 if sock.response else 2.0)
    with pytest.raises(rpc.RpcTimeoutError):
        rpc.RpcClient(sock).require_diagnostic_memory(deadline=2)
    assert not sock.closed and sock.timeout == 2
