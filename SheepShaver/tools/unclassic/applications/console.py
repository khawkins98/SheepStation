"""One disposable Mac console connection. Never interpret or log shell text."""

import select
import socket
import time

from records import record

OWNER = ("T", 1)


def forward(port, data, menu):
    # The Mac keyboard sends only ASCII. Native menu grace is out of band
    # because a long Toolbox menu stalls both sibling applications.
    keys = bytearray()
    for c in data:
        if c == 254:
            menu.begin(OWNER, time.monotonic())
        elif c == 255:
            menu.finish(OWNER, time.monotonic())
        elif c < 128:
            keys.append(c)
        else:
            raise ValueError("non-ASCII terminal input")
    if keys:
        port.sendall(bytes([len(keys)]) + keys)


def pump(peer, port, stop, menu):
    port.settimeout(2)
    port.sendall(b"GO\n")
    record("Terminal attached", flush=True)
    peer.setblocking(False)
    pending = bytearray()
    remaining = 0
    while not stop.is_set():
        # At most one PTY output record in flight. Backpressure on Mac
        # redraws must not prevent a Control-C or Quit in the other direction.
        reads, writes, _ = select.select(
            [peer] if pending else [peer, port], [peer] if pending else [], [], 0.2
        )
        if peer in reads:
            data = peer.recv(128)
            if not data:
                return
            forward(port, data, menu)
        if peer in writes:
            sent = peer.send(pending)
            if not sent:
                return
            del pending[:sent]
        if port in reads:
            data = port.recv(remaining or 1)
            if not data:
                raise EOFError
            if remaining:
                remaining -= len(data)
                pending.extend(data)
            else:
                remaining = data[0]
                if not remaining:
                    return


def relay(listener, port, stop, menu):
    with listener, port:
        try:
            while not stop.is_set():
                if select.select([listener], [], [], 0.2)[0]:
                    peer, _ = listener.accept()
                    with peer:
                        pump(peer, port, stop, menu)
                    return
        except (OSError, EOFError, ValueError) as exc:
            record("Terminal retired", type(exc).__name__, flush=True)
        finally:
            menu.finish(OWNER, time.monotonic())
            try:
                port.settimeout(1)
                port.sendall(b"\x00")
            except OSError:
                pass
            record("Terminal closed", flush=True)
