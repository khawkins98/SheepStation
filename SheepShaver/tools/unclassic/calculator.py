"""Adapter for a single dedicated, offline Wayland calculator session."""
from pathlib import Path
import os
import re
import select
import time

# No text, shell syntax, focus switching, arbitrary keysyms or shell commands
# cross this channel. Only the dedicated calculator agent sees these records.
KEYS = (b"plus", b"minus", b"multiply", b"divide", b"enter",
        b"clear", b"backspace", b"period")
CLICK = re.compile(rb"UW CLICK ([0-9]{1,3}) ([0-9]{1,3})")
FRAME = re.compile(rb"UW [1-9][0-9]{0,9} [0-9a-f]{49152}")


def allowed(line):
    if line == b"UW GET 0 0":
        return True
    if line.startswith(b"UW KEY ") and line.endswith(b" 0"):
        key = line[7:-2]
        return key in KEYS or (len(key) == 1 and key.isdigit())
    match = CLICK.fullmatch(line)
    return bool(match and int(match[1]) < 512 and int(match[2]) < 384)


def disks(folder, work):
    result = []
    for name in ("repo", "helper"):
        path = (Path(folder) / (name + ".tar")).resolve(strict=True)
        if not path.is_file() or path.stat().st_size % 512:
            raise ValueError(f"Expected block-aligned tar file {path}")
        disk = work / (name + ".tar")
        disk.symlink_to(path)
        result += ["-drive", f"file={disk},format=raw,if=none,id={name},readonly=on",
                   "-device", f"virtio-blk-pci,drive={name}"]
    return result


def bootstrap(linux, cancel):
    # The login and command are fixed host inputs to the pinned, RAM-only
    # Alpine live system. No Mac is running until the shell has been replaced.
    steps = [
        (b"localhost login: ", b"root\r", 30),
        (b"localhost:~# ", b"cd /tmp && tar xf /dev/vdc && exec sh /tmp/start.sh\r", 10),
        (b"\nUW READY\n", b"", 90),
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
            del pending[:-8192]
        if reply:
            linux.stdin.write(reply)
    print("Wayland calculator ready", flush=True)
