"""Private VDE peer. Learn the guest's AppleTalk address and challenge its AEP socket."""

import argparse
import ctypes as c
import ctypes.util
import json
import os
from pathlib import Path
import secrets
import select
import struct
import sys
import time

GUEST = bytes.fromhex("525400123456")
PEER = bytes.fromhex("525400123457")
DDP = bytes.fromhex("aaaa03080007809b")
AARP = bytes.fromhex("aaaa0300000080f3")


def echo_matches(frame, target, nonce, *, reply):
    """Match one complete EtherTalk Phase 2 AEP frame, excluding Ethernet padding."""
    net, node = target
    my = 203 if node != 203 else 204
    destination, source = (PEER, GUEST) if reply else (GUEST, PEER)
    nodes = (my, node, 221, 4) if reply else (node, my, 4, 221)
    ddp_len = 14 + len(nonce)
    size = 14 + len(DDP) + ddp_len
    if len(frame) != max(60, size):
        return False
    if frame[:22] != destination + source + struct.pack(">H", len(DDP) + ddp_len) + DDP:
        return False
    length, checksum, dst_net, src_net, *fields = struct.unpack(">HHHHBBBBB", frame[22:35])
    return (length == ddp_len and dst_net == src_net == net
            and fields == [*nodes, 4]
            and frame[35:size] == bytes([2 if reply else 1]) + nonce)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("socket", type=Path, help="private VDE switch directory")
    parser.add_argument(
        "artifacts", type=Path, help="existing run-specific output directory"
    )
    parser.add_argument("--challenge", help="caller-owned hex challenge (16–64 bytes)")
    parser.add_argument("--timeout", type=float, default=310)
    parser.add_argument("--label", default="i2853-test-peer")
    args = parser.parse_args()
    sock, root = args.socket, args.artifacts
    nonce = bytes.fromhex(args.challenge) if args.challenge else secrets.token_bytes(16)
    if not 16 <= len(nonce) <= 64:
        parser.error("challenge must contain 16–64 bytes")
    with (root / "challenge").open("x") as challenge:
        challenge.write(nonce.hex())
    library = ctypes.util.find_library("vdeplug")
    if not library:
        raise SystemExit("libvdeplug is required")
    lib = c.CDLL(library)
    ptr = c.c_void_p
    for name, out, types in [
        ("vde_open_real", ptr, [c.c_char_p, c.c_char_p, c.c_int, ptr]),
        ("vde_datafd", c.c_int, [ptr]),
        ("vde_close", c.c_int, [ptr]),
        ("vde_send", c.c_ssize_t, [ptr, ptr, c.c_size_t, c.c_int]),
        ("vde_recv", c.c_ssize_t, [ptr, ptr, c.c_size_t, c.c_int]),
    ]:
        f = getattr(lib, name)
        f.restype = out
        f.argtypes = types
    conn = lib.vde_open_real(os.fsencode(sock), os.fsencode(args.label), 1, None)
    if not conn:
        raise SystemExit("vde connect failed")
    fd = lib.vde_datafd(conn)
    start = time.monotonic()


    def event(kind, **details):
        print(
            json.dumps(dict(t=round(time.monotonic() - start, 2), event=kind, **details)),
            flush=True,
        )


    def send(mac, llc, body):
        msg = llc + body
        frame = (mac + PEER + struct.pack(">H", len(msg)) + msg).ljust(60, b"\0")
        if lib.vde_send(conn, frame, len(frame), 0) != len(frame):
            raise OSError("VDE peer could not send the complete frame")
        return frame


    def paddr(net, node):
        return struct.pack(">BHB", 0, net, node)


    def aa(dest, op, spa, tha, tpa):
        send(
            dest, AARP, struct.pack(">HHBBH", 1, 0x809B, 6, 4, op) + PEER + spa + tha + tpa
        )


    target = None
    challenged = None
    attempt = 0
    last = 0
    packets = 0
    try:
        event("peer-attached", label=args.label, socket=str(sock))
        while time.monotonic() - start < args.timeout:
            if target and time.monotonic() - last > 3:
                net, node = target
                my = 203 if node != 203 else 204
                # Resolve the virtual peer on the same isolated cable before the AEP exchange.
                aa(GUEST, 1, paddr(net, my), bytes(6), paddr(net, node))
                data = b"\x01" + nonce
                body = (
                    struct.pack(
                        ">HHHHBBBBB", 13 + len(data), 0, net, net, node, my, 4, 221, 4
                    )
                    + data
                )
                request = send(GUEST, DDP, body)
                challenged = (net, node, my)
                attempt += 1
                event("AEP-request", target=target, attempt=attempt, frame=request.hex())
                last = time.monotonic()
            if not select.select([fd], [], [], 0.4)[0]:
                continue
            buf = c.create_string_buffer(2048)
            n = lib.vde_recv(conn, buf, len(buf), 0)
            f = buf.raw[: max(n, 0)]
            if len(f) < 22 or f[6:12] != GUEST:
                continue
            packets += 1
            if packets < 10:
                event("guest-frame", length=len(f), type=f[12:14].hex(), llc=f[14:22].hex())
            if f[14:22] == AARP and len(f) >= 50:
                op = int.from_bytes(f[28:30], "big")
                spa = f[36:40]
                tpa = f[46:50]
                addr = spa if spa[3] else tpa
                if addr[3] and addr[3] < 254:
                    target = (int.from_bytes(addr[1:3], "big"), addr[3])
                event("guest-AARP", op=op, source=spa.hex(), target=tpa.hex())
                if target:
                    net, node = target
                    my = 203 if node != 203 else 204
                    if op == 1 and tpa == paddr(net, my):
                        aa(GUEST, 2, tpa, GUEST, spa)
            if f[14:22] == DDP and len(f) >= 35:
                net, node = int.from_bytes(f[28:30], "big"), f[31]
                if node and node < 254:
                    target = (net, node)
                event("guest-DDP", source=[net, node], ddp_type=f[34], sock=f[32])
                if (
                    challenged == (net, node, f[30])
                    and echo_matches(f, (net, node), nonce, reply=True)
                ):
                    event("AEP-PASS", nonce=nonce.hex(), target=(net, node), frame=f.hex())
                    sys.exit(0)
        event("unmeasured", guest_frames=packets, attempts=attempt)
        sys.exit(4)
    finally:
        lib.vde_close(conn)


if __name__ == "__main__":
    main()
