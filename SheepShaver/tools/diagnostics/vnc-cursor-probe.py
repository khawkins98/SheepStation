#!/usr/bin/env python3
"""Ask our VNC server, at the RFB wire level, what it sends for the cursor.

    SheepShaver/tools/vnc-cursor-probe.py <port> [--move]  # e.g. 5900 + slot

WHY THIS EXISTS: the e2e harness drives vncdotool, which never requests the cursor
pseudo-encoding (-239). So it can only ever exercise libvncserver's framebuffer-COMPOSITE
fallback -- it is structurally blind to the negotiated path that noVNC (and therefore
SheepStation) actually uses. This client negotiates -239/-240/-232 explicitly and reports
what comes back, which is the only way to answer "does a real client get a cursor?".

Typical use, against a slot boot with `hardcursor true` in its prefs:

    NS_SLOT_ALLOW_NO_DISK=1 SheepShaver/tools/ss-slot-boot.sh --profile heavy-finder \
        --timeout 200 -- --prefs /path/with/hardcursor.prefs
    SheepShaver/tools/vnc-cursor-probe.py 590<SLOT>

NS_SLOT_ALLOW_NO_DISK=1 is required here (#1191): heavy-finder enables the machine-layer
ATA device gate, and this probe's whole point is negotiating the cursor encoding against
the early boot screen before any disk mount matters, so there is deliberately no
NS_M18_ATA_IMAGE/NS_M18_ATAPI_IMAGE/`disk` line behind it. Without the opt-out,
ss-slot-boot.sh's no-bootable-disk guard refuses the launch before the emulator starts.

Expected on a healthy hardcursor session (#636):

    RESULT cursor_rects=1 pointer_pos=1 fb_rects=1
      cursor: 16x16 hotspot=(1,1)
    VERDICT: PASS - negotiated cursor pseudo-encoding delivered

The hotspot is worth reading, not just the count: cscDrawHardwareCursor reports the cursor's
TOP-LEFT while libvncserver positions by HOTSPOT, and getting that wrong renders the pointer
offset by exactly the hotspot while every other signal still looks healthy (#636/#431).

No dependencies -- plain sockets, so it runs anywhere python3 does.
"""
import socket, struct, sys, time

HOST, PORT = "127.0.0.1", int(sys.argv[1])
ENC_RAW, ENC_CURSOR, ENC_XCURSOR, ENC_POINTER_POS = 0, -239, -240, -232

def recvn(s, n):
    buf = b""
    while len(buf) < n:
        c = s.recv(n - len(buf))
        if not c:
            raise EOFError(f"closed with {len(buf)}/{n}")
        buf += c
    return buf

s = socket.create_connection((HOST, PORT), timeout=20)
ver = recvn(s, 12)
s.sendall(b"RFB 003.008\n")
n = recvn(s, 1)[0]
sectypes = list(recvn(s, n))
if 1 not in sectypes:
    print(f"FAIL: server offers {sectypes}, no None auth"); sys.exit(1)
s.sendall(bytes([1]))
if struct.unpack(">I", recvn(s, 4))[0] != 0:
    print("FAIL: security handshake"); sys.exit(1)
s.sendall(bytes([1]))                       # shared
w, h = struct.unpack(">HH", recvn(s, 4))
pf = recvn(s, 16)
namelen = struct.unpack(">I", recvn(s, 4))[0]
name = recvn(s, namelen).decode(errors="replace")
bpp = pf[0]
print(f"connected: {w}x{h} bpp={bpp} name={name!r}")

encs = [ENC_CURSOR, ENC_XCURSOR, ENC_POINTER_POS, ENC_RAW]
s.sendall(struct.pack(">BBH", 2, 0, len(encs)) + b"".join(struct.pack(">i", e) for e in encs))
print(f"requested encodings: {encs}  (cursor pseudo-encoding = {ENC_CURSOR})")

cursor_rects, pointer_pos, fb_rects = 0, 0, 0
cursor_dims = None
deadline = time.time() + 25
while time.time() < deadline and cursor_rects == 0:
    s.sendall(struct.pack(">BBHHHH", 3, 0, 0, 0, w, h))    # FramebufferUpdateRequest
    msg = recvn(s, 1)[0]
    if msg != 0:
        continue
    recvn(s, 1)
    nrects = struct.unpack(">H", recvn(s, 2))[0]
    for _ in range(nrects):
        rx, ry, rw, rh, enc = struct.unpack(">HHHHi", recvn(s, 12))
        if enc == ENC_CURSOR:
            cursor_rects += 1
            cursor_dims = (rw, rh, rx, ry)
            npx = rw * rh * (bpp // 8)
            nmask = ((rw + 7) // 8) * rh
            recvn(s, npx + nmask)
        elif enc == ENC_XCURSOR:
            cursor_rects += 1
            cursor_dims = (rw, rh, rx, ry)
            recvn(s, 6 + 2 * (((rw + 7) // 8) * rh))
        elif enc == ENC_POINTER_POS:
            pointer_pos += 1
        elif enc == ENC_RAW:
            fb_rects += 1
            recvn(s, rw * rh * (bpp // 8))
        else:
            print(f"  (unhandled encoding {enc}; stopping)"); deadline = 0; break

print(f"RESULT cursor_rects={cursor_rects} pointer_pos={pointer_pos} fb_rects={fb_rects}")
if cursor_dims:
    print(f"  cursor: {cursor_dims[0]}x{cursor_dims[1]} hotspot=({cursor_dims[2]},{cursor_dims[3]})")

if len(sys.argv) == 3 and sys.argv[2] == "--move":
    # A framebuffer repaint can follow a click even when the VNC overlay is
    # stale. Require a new PointerPos pseudo-rectangle after the injected move
    # to measure the overlay itself, not pixels behind it.
    s.sendall(struct.pack(">BBHH", 5, 0, w - 23, h - 19))
    required = pointer_pos + 1
    deadline = time.time() + 25
    while time.time() < deadline and pointer_pos < required:
        s.sendall(struct.pack(">BBHHHH", 3, 0, 0, 0, w, h))
        if recvn(s, 1)[0] != 0:
            continue
        recvn(s, 1)
        nrects = struct.unpack(">H", recvn(s, 2))[0]
        for _ in range(nrects):
            rx, ry, rw, rh, enc = struct.unpack(">HHHHi", recvn(s, 12))
            if enc == ENC_CURSOR:
                cursor_rects += 1
                recvn(s, rw * rh * (bpp // 8) + ((rw + 7) // 8) * rh)
            elif enc == ENC_XCURSOR:
                cursor_rects += 1
                recvn(s, 6 + 2 * (((rw + 7) // 8) * rh))
            elif enc == ENC_POINTER_POS:
                pointer_pos += 1
            elif enc == ENC_RAW:
                fb_rects += 1
                recvn(s, rw * rh * (bpp // 8))
    print(f"MOVE RESULT pointer_pos={pointer_pos} required={required}")
    if pointer_pos < required:
        print("VERDICT: FAIL - move produced no cursor-position pseudo-rectangle")
        sys.exit(1)
elif len(sys.argv) != 2:
    print("usage: vnc-cursor-probe.py <port> [--move]")
    sys.exit(2)

print("VERDICT:", "PASS - negotiated cursor pseudo-encoding delivered"
      if cursor_rects else "FAIL - no cursor rect received")
