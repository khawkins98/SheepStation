"""Disposable Mac console connections. Never interpret or log shell text."""

import select
import socket
import time

from records import record

OWNER = ("T", 1)


def forward(port, data, menu, owner=OWNER):
    # The Mac keyboard sends only ASCII. Native menu grace is out of band
    # because a long Toolbox menu stalls both sibling applications.
    keys = bytearray()
    for c in data:
        if c == 254:
            menu.begin(owner, time.monotonic())
        elif c == 255:
            menu.finish(owner, time.monotonic())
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


# Only the documents workspace provisions the U socket. FE67 rejects this
# byte in W requests. A crash or reset closes the stream without sending X.
DETACH = b"\xfd"
MAX_LAUNCHES = 12


def barrier(port, attempt):
    # PTY data is arbitrary, including NUL and forged END lines. Read this
    # record only after the output frame parser consumed its zero length.
    marker = f"END {attempt}\n".encode()
    deadline = time.monotonic() + 8
    while marker:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError
        port.settimeout(remaining)
        part = port.recv(len(marker))
        if not part or not marker.startswith(part):
            raise ValueError("invalid terminal barrier")
        marker = marker[len(part) :]


def is_detach(data):
    if DETACH not in data:
        return False
    if data.count(DETACH) != 1 or not data.endswith(DETACH):
        raise ValueError("invalid terminal detach")
    return True


def managed_pump(peer, port, stop, menu, attempt):
    owner = ("T", attempt)
    port.settimeout(2)
    port.sendall(f"GO {attempt}\n".encode())
    record("Terminal attached", attempt, flush=True)
    peer.setblocking(False)
    pending = bytearray()
    remaining = 0
    detached = False
    # Either the user closes the Mac window or the shell exits first.
    # After an explicit X, finish consuming any partial output record
    # before interpreting a zero-length record as EOF.
    deadline = None
    while not stop.is_set():
        if deadline is not None and time.monotonic() >= deadline:
            raise TimeoutError
        reads = [] if detached else [peer]
        if not pending:
            reads.append(port)
        ready, writable, _ = select.select(reads, [peer] if pending else [], [], 0.2)
        if peer in ready:
            data = peer.recv(128)
            if not data:
                port.sendall(b"\0")
                raise EOFError
            if is_detach(data):
                # Discard coalesced keys on Quit, just as the client drops
                # any unsent keystrokes when the window closes.
                detached = True
                pending.clear()
                deadline = time.monotonic() + 8
                port.sendall(b"\0")
            else:
                forward(port, data, menu, owner)
        if peer in writable and pending:
            try:
                sent = peer.send(pending)
            except BrokenPipeError:
                # A concurrent X can close the read half first. Require its
                # explicit marker from the other direction before reuse.
                pending.clear()
                continue
            if not sent:
                raise EOFError
            del pending[:sent]
        if port in ready:
            data = port.recv(remaining or 1)
            if not data:
                raise EOFError
            if remaining:
                remaining -= len(data)
                if not detached:
                    pending.extend(data)
            elif data[0]:
                remaining = data[0]
            else:
                if not detached:
                    port.sendall(b"\0")
                    peer.shutdown(socket.SHUT_WR)
                barrier(port, attempt)
                break
    # Shell EOF alone doesn't authorize a successor. Discard input queued
    # by Classic before it observed EOF, then wait for Command-Q.
    while not detached and not stop.is_set():
        if select.select([peer], [], [], 0.2)[0]:
            data = peer.recv(128)
            if not data:
                raise EOFError
            if is_detach(data):
                detached = True


def managed(listener, port, stop, menu):
    # No successor can reach Linux until the previous reader, writer,
    # descendants and private home have all been retired.
    with listener, port:
        try:
            for attempt in range(1, MAX_LAUNCHES + 1):
                while not stop.is_set():
                    ready, _, _ = select.select([listener, port], [], [], 0.2)
                    if port in ready:
                        raise ValueError("unexpected terminal data")
                    if listener in ready:
                        break
                else:
                    return
                peer, _ = listener.accept()
                try:
                    with peer:
                        managed_pump(peer, port, stop, menu, attempt)
                finally:
                    menu.finish(("T", attempt), time.monotonic())
                record("Terminal closed", attempt, flush=True)
        except (OSError, EOFError, ValueError) as exc:
            record("Terminal retired", type(exc).__name__, flush=True)
