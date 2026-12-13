"""Offline production Vnc -> synchronous proxy -> vncdotool -> RFB controls.

Only reactor scheduling and connection establishment are replaced. No socket,
handshake, guest, or source-extracted stand-in is involved in these wire checks.
"""
import struct

import pytest
from twisted.internet.testing import StringTransport
from vncdotool import api, client, rfb

from sse2e import vnc as vnc_module


SHIFT = 0xffe1


def press(key, modifier=None):
    """Independent ordinary-RFB edge expectation; releases reverse chord order."""
    if modifier is None:
        return [(1, key), (0, key)]
    return [(1, modifier), (1, key), (0, key), (0, modifier)]


@pytest.fixture(params=[False, True], ids=['default', 'frame-receipt'])
def wire_vnc(request, monkeypatch, tmp_path):
    # api.connect still constructs its actual factory and ThreadedVNCClientProxy.
    # Immediate Deferred callbacks replace the reactor thread; the real client
    # and inherited RFBClient.keyEvent write into a memory-only transport.
    monkeypatch.setattr(api.reactor, 'running', True)
    monkeypatch.setattr(api.reactor, 'callWhenRunning', lambda fn, *a: fn(*a))
    monkeypatch.setattr(api.reactor, 'callFromThread', lambda fn, *a: fn(*a))
    connected = []

    def offline_connect(factory, host, port, family):
        protocol = factory.buildProtocol(None)
        protocol.transport = StringTransport()
        factory.clientConnectionMade(protocol)
        connected.append(protocol)

    monkeypatch.setattr(api, 'factory_connect', offline_connect)
    options = ({'frame_receipt_dir': tmp_path,
                'frame_run_nonce': '0123456789abcdef'} if request.param else {})
    vnc = vnc_module.Vnc(**options)
    assert isinstance(vnc._client, api.ThreadedVNCClientProxy)
    assert len(connected) == 1
    protocol = connected[0]
    factory_type = (vnc_module._NoCursorCaptureFactory if request.param
                    else vnc_module._VncFactory)
    assert type(vnc._client.factory) is factory_type
    assert type(protocol) is vnc_module._ResizeAwareClient
    assert isinstance(protocol, client.VNCDoToolClient)
    assert protocol.keyEvent.__func__ is rfb.RFBClient.keyEvent
    assert protocol.factory.force_caps is False
    assert protocol.factory.nocursor is request.param
    return vnc, protocol


def edges(protocol):
    raw = protocol.transport.value()
    assert len(raw) % 8 == 0
    result = []
    for offset in range(0, len(raw), 8):
        packet = raw[offset:offset + 8]
        kind, down, key = struct.unpack('!BBxxI', packet)
        assert kind == 4 and down in (0, 1) and packet[2:4] == b'\0\0'
        result.append((down, key))
    return result


@pytest.mark.parametrize('force_caps', [False, True])
@pytest.mark.parametrize('text,expected', [
    ('abc xyz.', sum((press(ord(c)) for c in 'abc xyz.'), [])),
    ('N', press(0x6e, SHIFT)),
    ('NewSheep aZ.', press(0x6e, SHIFT) +
     sum((press(ord(c)) for c in 'ew'), []) + press(0x73, SHIFT) +
     sum((press(ord(c)) for c in 'heep a'), []) + press(0x7a, SHIFT) + press(0x2e)),
    ('', []),
])
def test_text_exact_wire_case_and_pacing(wire_vnc, monkeypatch,
                                        force_caps, text, expected):
    vnc, protocol = wire_vnc
    protocol.factory.force_caps = force_caps
    calls = []
    pauses = []
    original = client.VNCDoToolClient.keyPress

    def recording_press(self, key):
        calls.append(key)
        return original(self, key)

    monkeypatch.setattr(client.VNCDoToolClient, 'keyPress', recording_press)
    monkeypatch.setattr(vnc_module.time, 'sleep',
                        lambda delay: pauses.append((delay, len(edges(protocol)))))
    vnc.type_text(text, delay=0.01)
    assert edges(protocol) == expected
    assert len(calls) == len(text)  # one production client call per character
    assert [delay for delay, _ in pauses] == [0.01] * len(text)
    cumulative = []
    count = 0
    for ch in text:
        count += 4 if 'A' <= ch <= 'Z' else 2
        cumulative.append(count)
    assert [count for _, count in pauses] == cumulative
    if pauses:
        assert pauses[-1][1] == len(expected)  # pacing follows completed wire press
    assert protocol.factory.force_caps is force_caps


@pytest.mark.parametrize('force_caps', [False, True])
def test_printable_ascii_uses_us_positions(wire_vnc, force_caps):
    vnc, protocol = wire_vnc
    protocol.factory.force_caps = force_caps
    shifted = dict(zip('~!@#$%^&*()_+{}|:"<>?', "`1234567890-=[]\\;',./", strict=True))
    text = ''.join(map(chr, range(32, 127)))
    vnc.type_text(text)
    expected = []
    for ch in text:
        base = shifted.get(ch, ch.lower())
        expected.extend(press(ord(base), SHIFT if base != ch else None))
    assert edges(protocol) == expected
    assert protocol.factory.force_caps is force_caps


@pytest.mark.parametrize('force_caps', [False, True])
def test_pipe_aliases_and_followup_on_one_proxy(wire_vnc, force_caps):
    vnc, protocol = wire_vnc
    protocol.factory.force_caps = force_caps
    for name in ('bar', '|', 'shift-backslash', 'shift-bslash', 'shift-bar'):
        vnc.key(name)
    vnc.key_down('bar')
    vnc.key_up('bar')
    vnc.key('rshift-bar')
    vnc.key('backslash')
    vnc.type_text('|a')
    assert edges(protocol) == (press(92, SHIFT) * 6 + press(92, 0xffe2) +
                               press(92) + press(92, SHIFT) + press(97))


@pytest.mark.parametrize('method', ['key', 'key_down', 'key_up'])
@pytest.mark.parametrize('force_caps', [False, True])
@pytest.mark.parametrize('bad', ['', 'shift--', 'ctrl-unknown', 'bad-a'])
def test_invalid_key_leaves_proxy_usable(wire_vnc, method, force_caps, bad):
    vnc, protocol = wire_vnc
    protocol.factory.force_caps = force_caps
    with pytest.raises(ValueError):
        getattr(vnc, method)(bad)
    vnc.key('a')
    assert edges(protocol) == press(97)


@pytest.mark.parametrize('method', ['key', 'key_down', 'key_up'])
@pytest.mark.parametrize('name', ['A-B', 'N-1'])
def test_force_caps_rejects_unsafe_chord_before_proxy(wire_vnc, method, name):
    vnc, protocol = wire_vnc
    protocol.factory.force_caps = True
    with pytest.raises(ValueError):
        getattr(vnc, method)(name)
    vnc.key('a')
    assert edges(protocol) == press(97)


def test_raw_multi_key_chord_without_force_caps(wire_vnc):
    vnc, protocol = wire_vnc
    vnc.key('A-B')
    assert edges(protocol) == [(1, 65), (1, 66), (0, 66), (0, 65)]


@pytest.mark.parametrize('force_caps', [False, True])
@pytest.mark.parametrize('name,expected', [
    ('shift-n', press(0x6e, SHIFT)),
    ('rshift-a', press(0x61, 0xffe2)),
    ('ctrl-c', press(0x63, 0xffe3)),
    ('meta-v', press(0x76, 0xffe7)),
])
def test_explicit_chords_are_unchanged(wire_vnc, force_caps, name, expected):
    vnc, protocol = wire_vnc
    protocol.factory.force_caps = force_caps
    vnc.key(name)
    assert edges(protocol) == expected


@pytest.mark.parametrize('force_caps', [False, True])
def test_raw_uppercase_key_retains_client_semantics(wire_vnc, force_caps):
    vnc, protocol = wire_vnc
    protocol.factory.force_caps = force_caps
    vnc.key('N')
    assert edges(protocol) == press(0x4e, SHIFT if force_caps else None)


def test_explicit_held_modifier_is_not_reinterpreted(wire_vnc, monkeypatch):
    vnc, protocol = wire_vnc
    monkeypatch.setattr(vnc_module.time, 'sleep', lambda _: None)
    vnc.type_text_with_modifier('aN', 'rshift')
    assert edges(protocol) == [(1, 0xffe2)] + press(0x61) + press(0x4e) + [(0, 0xffe2)]
