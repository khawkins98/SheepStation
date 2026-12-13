"""Adapter for a single dedicated, offline Wayland session."""
from pathlib import Path
import os
import re
import select
import time

# Only protocol tokens cross the serial channel. The dedicated client
# determines how those tokens map to Linux input. Never pass raw keysyms.
KEYS = (b"plus", b"minus", b"multiply", b"divide", b"enter",
        b"clear", b"backspace", b"period")
WEB_KEYS = (b"space backspace enter escape tab period minus up down left right "
            b"pageup pagedown back forward reload home").split()
CLICK = re.compile(rb"UW CLICK ([0-9]{1,3}) ([0-9]{1,3})")
FRAME = re.compile(rb"UW [1-9][0-9]{0,9} [0-9a-f]{49152}")


def allowed(line, browser=False):
    if line == b"UW GET 0 0":
        return True
    if line.startswith(b"UW KEY ") and line.endswith(b" 0"):
        key = line[7:-2]
        if browser:
            return key in WEB_KEYS or re.fullmatch(rb"[a-z0-9]", key) is not None
        return key in KEYS or (len(key) == 1 and key.isdigit())
    match = CLICK.fullmatch(line)
    return bool(match and int(match[1]) < 512 and int(match[2]) < 384)


def disks(folder, work, browser=False):
    result = []
    names = ("repo", "helper", "site") if browser else ("repo", "helper")
    for name in names:
        path = (Path(folder) / (name + ".tar")).resolve(strict=True)
        if not path.is_file() or path.stat().st_size % 512:
            raise ValueError(f"Expected block-aligned tar file {path}")
        disk = work / (name + ".tar")
        disk.symlink_to(path)
        result += ["-drive", f"file={disk},format=raw,if=none,id={name},readonly=on",
                   "-device", f"virtio-blk-pci,drive={name}"]
    return result


def bootstrap(linux, cancel, browser=False):
    # The login and command are fixed host inputs to the pinned, RAM-only
    # Alpine live system. No Mac is running until the shell has been replaced.
    # Catch swapped media before starting a Mac with the wrong client.
    ready, other = b"\nUW READY\n", b"\nUW READY WEB\n"
    if browser:
        ready, other = other, ready
    steps = [
        (b"localhost login: ", b"root\r", 30),
        (b"localhost:~# ", b"cd /tmp && tar xf /dev/vdc && exec sh /tmp/start.sh\r", 10),
        (ready, b"", 90),
    ]
    for token, reply, timeout in steps:
        pending = bytearray()
        deadline = time.monotonic() + timeout
        while token not in pending:
            if cancel.signum:
                return
            if time.monotonic() >= deadline:
                raise TimeoutError(f"Linux startup timed out waiting for {token!r}")
            if not select.select([linux.stdout], [], [], 0.25)[0]:
                continue
            data = os.read(linux.stdout.fileno(), 4096)
            if not data:
                raise RuntimeError("Linux stopped during Wayland startup")
            pending.extend(data)
            if token == ready and other in pending:
                raise RuntimeError("Wayland helper does not match the selected application")
            del pending[:-8192]
        if reply:
            linux.stdin.write(reply)
    print("Wayland Firefox ready" if browser else "Wayland calculator ready", flush=True)


class FrameStream:
    """Track complete pixels to compare the Linux stream with QuickDraw output."""

    def __init__(self):
        self.revision = 0
        self.pixels = None

    def apply(self, record):
        if FRAME.fullmatch(record):
            _, rev, pixels = record.split()
            image = bytearray.fromhex(pixels.decode())
        elif re.fullmatch(rb"UD [1-9][0-9]{0,9} (?:-|[0-9a-f]{131,49125})", record):
            _, rev, rows = record.split()
            if self.pixels is None or int(rev) != self.revision + 1:
                return None
            if rows == b"-":
                rows = b""
            if len(rows) % 131:
                return None
            image = self.pixels.copy()
            previous = -1
            for i in range(0, len(rows), 131):
                y = int(rows[i:i+3], 16)
                if not previous < y < 384:
                    return None
                previous = y
                image[y*64:(y+1)*64] = bytes.fromhex(rows[i+3:i+131].decode())
        else:
            return None
        if not self.revision < int(rev) <= 0xffffffff:
            return None
        self.revision = int(rev)
        self.pixels = image
        return image
