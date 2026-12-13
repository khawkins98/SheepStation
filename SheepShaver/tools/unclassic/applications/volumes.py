"""One private byte stream. Neither filenames nor document data enter the log."""

import select
import socket


def relay(listener, port, stop):
    # The Mac owns authorisation and HFS. The host cannot turn a path into
    # a host file, and never needs to parse either guest's filesystem data.
    try:
        listener.settimeout(0.2)
        while not stop.is_set():
            try:
                peer, _ = listener.accept()
                break
            except TimeoutError:
                continue
        else:
            return
        with peer:
            listener.close()
            peer.setblocking(False)
            port.setblocking(False)
            pending = {peer: bytearray(), port: bytearray()}
            other = {peer: port, port: peer}
            while not stop.is_set():
                read, write, _ = select.select(
                    [s for s in pending if not pending[other[s]]],
                    [s for s in pending if pending[s]],
                    [],
                    0.2,
                )
                for s in read:
                    data = s.recv(8192)
                    if not data:
                        return
                    pending[other[s]].extend(data)
                for s in write:
                    count = s.send(pending[s])
                    if not count:
                        return
                    del pending[s][:count]
    except OSError:
        return
    finally:
        # A QEMU backend can hold the virtual port open after host EOF.
        # Wake an idle reader with an invalid status, then close for good.
        try:
            port.settimeout(0.2)
            port.sendall(b"-")
        except OSError:
            pass
        port.close()
