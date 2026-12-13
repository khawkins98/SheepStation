"""Private, bounded Notes archive and virtio service. One trusted writer."""

import hashlib
import json
import os
import re
import select
import tempfile
import time
from pathlib import Path


def shortcut(work, rec, file):
    raw = file.read_bytes()
    marker = b"UCPIN0123456789A"
    if raw.count(marker) != 1:
        raise ValueError("launcher template")
    app = work / "LinuxNotes.bin"
    app.write_bytes(raw.replace(marker, rec["token"].encode()))
    return app


def validate(data):
    # Accept only the compact schema the guest can load again. A
    # truncated or incompatible checkpoint must never replace a good one.
    state = json.loads(data)
    if type(state) != dict or list(state) != ["Rev", "Docs", "Saved"]:
        raise ValueError("schema")
    rev, docs, saved = state.values()
    if (
        type(rev) != int
        or not 0 < rev < 2**64
        or type(docs) != list
        or len(docs) != 2
        or type(saved) != dict
        or len(saved) > 16
    ):
        raise ValueError("size")

    def validtext(t):
        return type(t) == str and re.fullmatch(r"[ -{}~]{0,192}", t)

    if list(saved) != sorted(saved) or not all(
        re.fullmatch("[a-z0-9]{1,16}", k) and validtext(v) for k, v in saved.items()
    ):
        raise ValueError("saved")
    names = set()
    for doc in docs:
        if type(doc) != dict or list(doc) != ["Name", "Text", "Dirty"]:
            raise ValueError("doc")
        n, t, d = doc.values()
        if type(n) != str or not validtext(t) or type(d) != bool:
            raise ValueError("types")
        if n and (n not in saved or n in names):
            raise ValueError("name")
        if not d and saved.get(n, "") != t:
            raise ValueError("dirty")
        names.add(n)
    # Go encoding/json escapes HTML-sensitive text by default.
    canonical = json.dumps(state, separators=(",", ":"))
    for c in "<>&":
        canonical = canonical.replace(c, chr(92) + "u%04x" % ord(c))
    if canonical.encode() != data:
        raise ValueError("noncanonical checkpoint")
    return rev


def commit(path, data):
    if not 0 < len(data) <= 28672:
        raise ValueError("state length")
    validate(data)
    payload = hashlib.sha256(data).hexdigest().encode() + b"\n" + data
    tmp = tempfile.NamedTemporaryFile(dir=path.parent, delete=False)
    try:
        with tmp:
            tmp.write(payload)
            tmp.flush()
            os.fsync(tmp.fileno())
        os.replace(tmp.name, path)
    except OSError:
        Path(tmp.name).unlink(missing_ok=True)
        raise
    # After rename, never report NO. Uncertain durability requires a new boot.
    try:
        fd = os.open(path.parent, os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.fsync(fd)
        finally:
            os.close(fd)
    except OSError as err:
        raise RuntimeError("uncertain checkpoint") from err


def load(path):
    if not path.exists():
        return b"NEW"
    if path.stat().st_size > 28737:
        raise ValueError("oversized state")
    digest, _, data = path.read_bytes().partition(b"\n")
    if hashlib.sha256(data).hexdigest().encode() != digest:
        raise ValueError("damaged note archive")
    return b"LOAD " + data.hex().encode()


class Session:
    def __init__(self, port, rec, path, menu):
        self.port = port
        self.menu = menu
        self.path = path
        self.buffer = b""
        self.token = rec["token"].encode()
        target = b"READY " + str(rec["version"]).encode()
        deadline = time.monotonic() + 15
        if self.read(deadline) != target:
            raise ValueError("Notes version mismatch")
        initial = load(path)
        self.rev = (
            0 if initial == b"NEW" else validate(bytes.fromhex(initial[5:].decode()))
        )
        os.set_blocking(port.fileno(), False)
        self.write(initial)
        if self.read() != b"LOADED":
            raise ValueError("state rejected")
        print("NOTES READY", "version", rec["version"], flush=True)

    def read(self, deadline=None):
        deadline = deadline or time.monotonic() + 4
        fd = self.port.fileno()
        while b"\n" not in self.buffer:
            if len(self.buffer) > 58000:
                raise ValueError("line limit")
            if not select.select([fd], [], [], max(0, deadline - time.monotonic()))[0]:
                raise TimeoutError("Notes")
            chunk = os.read(fd, 4096)
            if not chunk:
                raise EOFError()
            self.buffer += chunk
        line, _, self.buffer = self.buffer.partition(b"\n")
        return line

    def write(self, data):
        fd = self.port.fileno()
        data += b"\n"
        end = time.monotonic() + 4
        while data:
            if not select.select([], [fd], [], max(0, end - time.monotonic()))[1]:
                raise TimeoutError("write")
            try:
                data = data[os.write(fd, data) :]
            except BlockingIOError:
                continue

    def request(self, cmd):
        self.write(cmd)
        result = self.read()
        if result.startswith(b"COMMIT "):
            data = bytes.fromhex(result[7:].decode())
            if cmd == b"VIEW" or validate(data) != self.rev + 1:
                raise ValueError("bad commit")
            try:
                commit(self.path, data)
            except OSError:
                self.write(b"NO")
            else:
                self.rev += 1
                self.write(b"OK")
            result = self.read()
        if not re.fullmatch(
            rb"VIEW [12]\|[A-Za-z]{1,20}\|[0-9]{1,20}(?:\|[01][a-z0-9]{0,16}\|[ -{}~]{0,192}){2}",
            result,
        ):
            raise ValueError("invalid reply")
        if int(result.split(b"|")[2]) != self.rev:
            raise ValueError("wrong state")
        print("REPLY", cmd[:2].decode(), *result.split(b"|")[1:3], flush=True)
        return result[5:]

    def relay(self, listener, stop):
        try:
            self._relay(listener, stop)
        except (OSError, ValueError, RuntimeError, EOFError) as err:
            print(
                "Notes disconnected. Restart to recover.",
                type(err).__name__,
                flush=True,
            )

        finally:
            self.menu.finish(("N", 1), time.monotonic())

    def _relay(self, listener, stop):
        # A logical reconnect discards any incomplete command. Only the
        # active tag can edit, and no path or executable is guest-selected.
        while not stop.is_set():
            if select.select([listener], [], [], 0.2)[0]:
                break
        else:
            return
        with listener.accept()[0] as peer:
            peer.settimeout(2)
            current = None
            line = b""
            while not stop.is_set():
                if not select.select([peer], [], [], 0.2)[0]:
                    continue
                chunk = peer.recv(256)
                if not chunk:
                    return
                line += chunk
                while b"\n" in line:
                    item, _, line = line.partition(b"\n")
                    if not item:
                        continue
                    tag, _, cmd = item.partition(b":")
                    if not re.fullmatch(rb"[0-9A-F]{8}", tag):
                        continue
                    if cmd.startswith(b"H"):
                        self.menu.finish(("N", 1), time.monotonic())
                        current = None
                        if cmd[1:] != self.token:
                            peer.sendall(tag + b":STALE\n")
                            continue
                        current = tag
                        cmd = b"VIEW"
                    elif tag == current and cmd in (b"M1", b"M0"):
                        if cmd == b"M1":
                            self.menu.begin(("N", 1), time.monotonic())
                        else:
                            self.menu.finish(("N", 1), time.monotonic())
                        cmd = b"VIEW"
                    elif tag != current or not re.fullmatch(
                        rb"(?:K[01][a-f0-9]{2}|[OS][01][a-z0-9]{0,16})", cmd
                    ):
                        continue
                    peer.sendall(tag + b":" + self.request(cmd) + b"\n")
                if len(line) > 80:
                    raise ValueError("oversized request")
