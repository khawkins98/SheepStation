"""One private byte stream. Neither filenames nor document data enter the log."""

import select


def relay(listener, port, stop):
    # The Mac owns authorisation and HFS. The host cannot turn a path into
    # a host file. Only the leading mount byte and response lengths matter.
    boundary = True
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
            peer.settimeout(1)
            port.settimeout(1)
            buf = bytearray()
            mounting = True
            need = 1
            while not stop.is_set():
                read, _, _ = select.select([peer, port], [], [], 0.2)
                if peer in read:
                    data = peer.recv(need - len(buf))
                    if not data:
                        return
                    buf.extend(data)
                    if len(buf) == need:
                        if mounting:
                            if buf != b"+":
                                return
                            mounting = False
                        elif need == 8:
                            need += int.from_bytes(buf[2:4], "big")
                            if need > 8 + 4096:
                                return
                            if need > 8:
                                continue
                        # A Stop between FE67 chunks must never complete a
                        # short read with the disconnect byte as file data.
                        boundary = False
                        port.sendall(buf)
                        boundary = True
                        buf.clear()
                        need = 8
                if port in read:
                    data = port.recv(8192)
                    if not data or mounting:
                        return
                    peer.sendall(data)
    except OSError:
        return
    finally:
        # A QEMU backend can hold the virtual port open after host EOF.
        # A failed send may have split a frame. Leave that to the watchdog.
        if boundary:
            try:
                port.settimeout(0.2)
                port.sendall(b"-")
            except OSError:
                pass
        port.close()
