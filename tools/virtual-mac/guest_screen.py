"""See and drive a lume guest's own screen through lume's loopback VNC server.
Never touches the host screen, and needs no privacy permission on host or guest.

  guest_screen.py VM shot out.png
  guest_screen.py VM click X Y [double]
  guest_screen.py VM drag X1 Y1 X2 Y2
  guest_screen.py VM type "text"
  guest_screen.py VM key cmd+q | return | escape | tab ...
Coordinates are pixels in the screenshot. LUME overrides the lume path."""
import ctypes, json, os, select, socket, struct, subprocess, sys, time, urllib.parse, zlib

LUME = os.environ.get("LUME", "/opt/homebrew/bin/lume")

def des(key, data):
    lib = ctypes.CDLL("/usr/lib/libSystem.B.dylib")
    key = bytes(int(f"{b:08b}"[::-1], 2) for b in key.ljust(8, b"\0")[:8])
    out, n = ctypes.create_string_buffer(16), ctypes.c_size_t()
    rc = lib.CCCrypt(0, 1, 2, key, ctypes.c_size_t(8), None, data, ctypes.c_size_t(16),
                     out, ctypes.c_size_t(16), ctypes.byref(n))
    assert rc == 0, rc
    return out.raw

class Screen:
    def __init__(self, vm):
        env = dict(os.environ, LUME_TELEMETRY_ENABLED="false", LUME_UPDATE_CHECK="false")
        out = subprocess.run([LUME, "get", vm, "--format", "json"], env=env, capture_output=True, text=True, check=True).stdout
        info = json.loads(out[min(i for i in (out.find("["), out.find("{")) if i >= 0):])
        info = info[0] if isinstance(info, list) else info
        u = urllib.parse.urlparse(info["vncUrl"])
        assert u.hostname in ("127.0.0.1", "localhost"), u.hostname
        self.s = socket.create_connection((u.hostname, u.port), 20)
        self.s.settimeout(30)
        self.rx(12); self.s.sendall(b"RFB 003.008\n")
        types = self.rx(self.rx(1)[0])
        if 2 in types:
            self.s.sendall(b"\x02")
            self.s.sendall(des(urllib.parse.unquote(u.password or "").encode(), self.rx(16)))
        else:
            assert 1 in types, types
            self.s.sendall(b"\x01")
        assert self.rx(4) == b"\0\0\0\0", "VNC login refused"
        self.s.sendall(b"\x01")
        self.w, self.h = struct.unpack(">HH", self.rx(4))
        self.rx(16); self.rx(struct.unpack(">I", self.rx(4))[0])
        self.fb, self.got = None, 0
        self.s.sendall(b"\0\0\0\0" + struct.pack(">BBBBHHHBBBxxx", 32, 24, 0, 1, 255, 255, 255, 16, 8, 0))
        self.s.sendall(struct.pack(">BxHii", 2, 2, 0, -223))
    def rx(self, n):
        b = bytearray()
        while len(b) < n:
            d = self.s.recv(min(1 << 20, n - len(b)))
            if not d: raise EOFError("VNC closed")
            b += d
        return bytes(b)
    def pump(self):
        """Handle one server message."""
        t = self.rx(1)[0]
        if t == 0:
            for _ in range(struct.unpack(">xH", self.rx(3))[0]):
                x, y, w, h, enc = struct.unpack(">HHHHi", self.rx(12))
                if enc == -223:
                    self.w, self.h, self.fb = w, h, None; continue
                assert enc == 0, enc
                d = self.rx(w * h * 4)
                if self.fb is None or len(self.fb) != self.w * self.h * 4: self.fb = bytearray(self.w * self.h * 4)
                for r in range(h):
                    o = ((y + r) * self.w + x) * 4
                    self.fb[o:o + w * 4] = d[r * w * 4:(r + 1) * w * 4]
                self.got += w * h
        elif t == 3: self.rx(3); self.rx(struct.unpack(">I", self.rx(4))[0])
        elif t == 1: self.rx(3); self.rx(6 * struct.unpack(">H", self.rx(2))[0])
        else: assert t == 2, t
    def shot(self, path):
        # Right after boot the server sends an all-black 1280x720 placeholder: ask again on the same connection.
        # It may not answer at all when nothing changed; the frame we hold is then current.
        end = time.time() + 60
        while True:
            self.got = 0
            self.s.sendall(struct.pack(">BBHHHH", 3, 0, 0, 0, self.w, self.h))
            while self.got < self.w * self.h and select.select([self.s], [], [], 2)[0]:
                size = (self.w, self.h); self.pump()
                if (self.w, self.h) != size: break
            if self.fb and len(self.fb) == self.w * self.h * 4 and any(self.fb): break
            if time.time() > end: return "guest screen stayed black"
            time.sleep(1)
        rows, fb = bytearray(), self.fb
        for y in range(self.h):
            row = fb[y * self.w * 4:(y + 1) * self.w * 4]
            rgb = bytearray(self.w * 3); rgb[0::3], rgb[1::3], rgb[2::3] = row[2::4], row[1::4], row[0::4]
            rows += b"\0" + rgb
        chunk = lambda k, d: struct.pack(">I", len(d)) + k + d + struct.pack(">I", zlib.crc32(k + d))
        try: out = open(path, "wb")
        except OSError as e: return f"cannot write the picture: {e}"  # an OSError in serve() would end the viewer
        with out: out.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", self.w, self.h, 8, 2, 0, 0, 0))
                               + chunk(b"IDAT", zlib.compress(bytes(rows), 6)) + chunk(b"IEND", b""))
        return f"ok {path} {self.w}x{self.h}"
    def inside(self, *xy):
        for x, y in zip(xy[::2], xy[1::2]): assert 0 <= x < self.w and 0 <= y < self.h, f"({x},{y}) is outside {self.w}x{self.h}"
    def ptr(self, x, y, b=0): self.s.sendall(struct.pack(">BBHH", 5, b, x, y)); time.sleep(.08)
    def click(self, x, y, n=1):
        self.inside(x, y)
        self.ptr(x, y)
        for _ in range(n): self.ptr(x, y, 1); self.ptr(x, y)
    def drag(self, x1, y1, x2, y2):
        self.inside(x1, y1, x2, y2)  # before the button goes down, or it would stay down
        self.ptr(x1, y1); self.ptr(x1, y1, 1); time.sleep(.3)
        for i in range(1, 21): self.ptr(x1 + (x2 - x1) * i // 20, y1 + (y2 - y1) * i // 20, 1)
        time.sleep(.3); self.ptr(x2, y2)
    def raw(self, sym, down): self.s.sendall(struct.pack(">BBxxI", 4, down, sym)); time.sleep(.04)
    KEYS = dict(cmd=0xffe9, alt=0xffe7, opt=0xffe7, shift=0xffe1, ctrl=0xffe3, enter=0xff0d, escape=0xff1b,
                tab=0xff09, delete=0xff08, up=0xff52, down=0xff54, left=0xff51, right=0xff53, space=0x20, f5=0xffc2)
    KEYS["return"] = 0xff0d
    def key(self, combo):
        syms = [self.KEYS.get(p) or ord(p) for p in combo.lower().split("+")]
        for k in syms: self.raw(k, 1)
        for k in reversed(syms): self.raw(k, 0)
    def type(self, text):
        for c in text:
            up = c.isupper() or c in '~!@#$%^&*()_+{}|:"<>?'
            if up: self.raw(0xffe1, 1)
            self.raw(ord(c), 1); self.raw(ord(c), 0)
            if up: self.raw(0xffe1, 0)

    def run(self, op, a):
        if op == "shot": return self.shot(a[0])
        if op == "click": self.click(int(a[0]), int(a[1]), 2 if "double" in a else 1)
        elif op == "drag": self.drag(*map(int, a))
        elif op == "type": self.type(a[0])
        elif op == "key": [self.key(k) for k in a]
        else: return "unknown command " + op
        return "ok"

def serve(vm, path):
    """Hold ONE viewer connection until the VM stops. Apple's VNC server (macOS 27.0) asserts and takes the VM down
    when a client reconnects soon after another disconnects, so never connect per command."""
    s = Screen(vm)
    l = socket.socket(socket.AF_UNIX); l.bind(path); os.chmod(path, 0o600); l.listen(4)
    try:
        while True:
            for r in select.select([l, s.s], [], [])[0]:
                if r is s.s: s.pump(); continue
                c, _ = l.accept()
                with c:
                    try: out = s.run(*json.loads(c.makefile().readline()))
                    except (ValueError, IndexError, AssertionError, TypeError, struct.error) as e: out = f"error {e!r}"
                    try: c.sendall(out.encode())
                    except OSError: pass  # the caller went away (Ctrl-C); keep the one connection open
    except (EOFError, OSError): pass
    finally: os.unlink(path)

if __name__ == "__main__":
    if len(sys.argv) < 3: sys.exit(__doc__)
    vm, op, a = sys.argv[1], sys.argv[2], sys.argv[3:]
    path = f"/tmp/guest-screen-{os.getuid()}-{vm}.sock"
    if op == "serve": serve(vm, path); sys.exit()
    if op == "shot": a[0] = os.path.abspath(a[0])
    for attempt in range(60):
        c = socket.socket(socket.AF_UNIX)
        try: c.connect(path); break
        except OSError:
            if attempt == 0:
                if os.path.exists(path): os.unlink(path)
                d = subprocess.Popen([sys.executable, "-I", os.path.abspath(__file__), vm, "serve"], start_new_session=True,
                                     stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=open(path + ".log", "w"))
            if d.poll() is not None: sys.exit("viewer failed: " + open(path + ".log").read()[-400:])
            time.sleep(.5)
    else: sys.exit("viewer did not start")
    c.sendall((json.dumps([op, a]) + "\n").encode())
    out = c.makefile().read()
    print(out); sys.exit(not out.startswith("ok"))
