"""Private host-side preferences for the Classic offline Software Center."""

import select
import time
import re

import catalog
from records import record


class Selection:
    """The host supplies an approved pair. Only a separate two-bit preference is mutable."""

    def __init__(self, root, apps, digest):
        if set(apps) != {"firefox", "galculator"}:
            raise ValueError("Software Center requires both approved packages")
        if not re.fullmatch("[a-f0-9]{64}", digest):
            raise ValueError("invalid archive pin")
        self.queue = self.library = None
        self.path = root / ("center-" + digest)
        self.versions = apps
        try:
            choice = catalog._read(self.path, 1)
        except FileNotFoundError:
            choice = b"3"
        if choice not in (b"0", b"1", b"2", b"3"):
            raise ValueError("invalid Software Center selection")
        self.current = self.desired = choice
        self.changes = 0

    @property
    def slots(self):
        return ("", "W", "C", "WC")[int(self.current)] + "T"

    def request(self, data):
        if self.queue is not None and data in (
            b"A",
            b"B",
            b"C",
            b"D",
            b"E",
            b"F",
            b"G",
        ):
            return self.queue.request(data)
        if data not in (b"?", b"0", b"1", b"2", b"3"):
            raise ValueError("bad selection")
        if data != b"?" and data != self.desired:
            if self.changes >= 64:
                raise ValueError("selection limit")
            self.changes += 1
            catalog._replace(self.path, data, 0o600)
            self.desired = data
            record("Center selected", self.slots, data.decode(), flush=True)
        return self.current + self.desired

    def serve(self, listener, stop, menu):
        try:
            self._serve(listener, stop, menu)
        finally:
            menu.finish(("S", 1), time.monotonic())

    def _serve(self, listener, stop, menu):
        # One request per connection. A client crash or a late reply cannot
        # put the next launch one response behind. Never pass any of this
        # stream to the Linux VM, a subprocess or an archive path.
        while not stop.is_set():
            if not select.select([listener], [], [], 0.2)[0]:
                continue
            with listener.accept()[0] as peer:
                peer.settimeout(1)
                try:
                    data = peer.recv(2)
                except OSError:
                    continue
                if data in (b"<", b">"):
                    track = menu.begin if data == b"<" else menu.finish
                    track(("S", 1), time.monotonic())
                    continue
                try:
                    reply = self.request(data)
                except ValueError:
                    continue
                except OSError:
                    # An fsync after rename can fail after publication. Do
                    # not claim a known selection or accept another mutation.
                    record("Center storage error", flush=True)
                    listener.close()
                    return
                try:
                    peer.sendall(reply)
                except OSError:
                    pass
