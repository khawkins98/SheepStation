"""Host-side HTTPS and HTTP fixtures for the SheepSSL qualification lane (#3757).

WHY a `.localhost` fixture: the bridge verifies the upstream named by the guest's `Host`
header, connecting `<host>:443` with Network.framework and macOS system trust
(`sheepssl_upstream.cpp`). The lane must not depend on the public internet for its verdict,
so the test names are `<arm>-<token>.sheepssl.localhost`:

* the host resolves every `*.localhost` name to loopback (measured 2026-12-04:
  `getaddrinfo("fixture.localhost") -> 127.0.0.1`), so the bridge's upstream reaches this
  fixture without touching /etc/hosts;
* the guest resolves the same names through slirp's `host_domain` pref (`--host_domain
  localhost`), which answers with the host's own `gethostbyname()` and feeds the bridge's
  DNS map (`socket.c resolve_dns_request()`);
* an unprivileged process may bind port 443 only on the wildcard address on this macOS
  (measured: `127.0.0.1:443` EACCES, `0.0.0.0:443` and `[::]:443` succeed), so the fixture
  binds the wildcard and closes every non-loopback peer before any TLS byte.

WHY a private CA and a proposed engine hook: macOS trust for Network.framework is the
user/admin/system trust store; no process-scoped switch exists (SSL_CERT_FILE is ignored,
a keychain search list or trust setting would change the user's login configuration, which
the lane must never do). Measured 2026-12-04 with the bridge's own SecTrust call: without an
anchor every local leaf fails as untrusted (-25318, or -67843 self-signed); with
`SecTrustSetAnchorCertificates` + `SecTrustSetAnchorCertificatesOnly` on the evaluated
SecTrust object only, the ok leaf verifies, the expired leaf gives -67818 (`trust:expired`)
and the wrong-name leaf -67602 (`trust:wrong-name`). The lane passes this run's CA as
`NS_SHEEPSSL_TEST_ANCHORS` for an engine hook proposed in the PR, never installs it anywhere.

What this does NOT establish: that the guest routes 127.0.0.1 through slirp (Open
Transport loopback behaviour is UNMEASURED until the first live run; the lane reports the
local arms UNMEASURED when no bridge connection names the host).
"""
from __future__ import annotations

import hashlib
import ipaddress
import json
import os
import re
import secrets
import shutil
import socket
import ssl
import subprocess
import tempfile
import threading
import time
from dataclasses import dataclass
from datetime import datetime, timedelta, timezone
from pathlib import Path
from typing import Callable, Optional

DOMAIN = "sheepssl.localhost"
WRONG_DOMAIN = "sheepssl.invalid"
TOKEN_RE = re.compile(r"[1-9][0-9]{7}")
LOCAL_ARMS = ("ok", "expired", "wronghost", "untrusted")
OPENSSL_CANDIDATES = ("/opt/homebrew/bin/openssl", "/opt/homebrew/opt/openssl@3/bin/openssl",
                      "/usr/local/bin/openssl")
HEAD_LIMIT = 16384


class FixtureUnavailable(RuntimeError):
    """The fixture cannot run on this host (tool, port or permission): its arms are UNMEASURED."""


def new_token() -> str:
    """Eight digits, never leading zero; fresh per run so no cached page can satisfy an arm."""
    return str(secrets.randbelow(90_000_000) + 10_000_000)


def valid_token(token: str) -> bool:
    return isinstance(token, str) and TOKEN_RE.fullmatch(token) is not None


@dataclass(frozen=True)
class RunNames:
    """Every name, path and title one run uses, all derived from its token."""
    token: str

    def __post_init__(self):
        if not valid_token(self.token):
            raise ValueError(f"invalid run token {self.token!r}")

    def host(self, arm: str) -> str:
        if arm not in LOCAL_ARMS:
            raise ValueError(f"unknown arm {arm!r}")
        return f"{arm}-{self.token}.{DOMAIN}"

    def wrong_name(self) -> str:
        return f"other-{self.token}.{WRONG_DOMAIN}"

    def segment(self) -> str:
        """The run token as a first path segment, `/tok-<8 digits>` (12 chars).

        The bridge logs only the site and the first path segment, cut at 16 characters
        (fe07a5d4c), so the token must be the whole first segment to be matched in clear.
        """
        return f"/tok-{self.token}"

    def path(self, arm: str) -> str:
        return f"{self.segment()}/{arm}"

    def title(self, arm: str) -> str:
        return f"SheepSSL fixture {arm} {self.token}"

    def arm_for_host(self, host: str) -> Optional[str]:
        host = host.lower().split(":")[0]
        for arm in LOCAL_ARMS:
            if host == self.host(arm):
                return arm
        return None


def page(names: RunNames, arm: str) -> bytes:
    return (f"<HTML><HEAD><TITLE>{names.title(arm)}</TITLE></HEAD><BODY>"
            f"<H1>SHEEPSSL {arm.upper()} OK</H1><H2>RUN {names.token}</H2></BODY></HTML>\r\n").encode("ascii")


# #47 slice 3: the simplifier arms' page, served on the ok host at `<segment>/simple`. Synthetic
# (written for this lane). It carries what the simplifier must change and a browser can show:
# a document.write script (its "SCRIPT RAN" line appears only in the original), HTML5 sectioning
# tags, Latin-1 both as named references and as raw UTF-8, &middot;, typographic punctuation and
# a euro sign. It has no link of its own, so the lane can find the banner's "View original" link
# as the blue text on the grey banner bar (find_link in run_sheepssl_922.py); yellow marks the page.
SIMPLE_CONTENT_TYPE = "text/html; charset=utf-8"


def simple_path(names: RunNames) -> str:
    return f"{names.segment()}/simple"


def simple_title(names: RunNames) -> str:
    return f"SheepSSL simple {names.token}"


def simple_page(names: RunNames) -> bytes:
    return (
        "<!DOCTYPE html>\n<html lang=\"en\"><head><meta charset=\"utf-8\">"
        f"<title>{simple_title(names)}</title>"
        "<link rel=\"preload\" href=\"/none.js\" as=\"script\">"
        "<script>document.write(\"<p>SCRIPT RAN</p>\");</script></head>\n"
        "<body bgcolor=\"#ffff00\" text=\"#000000\">\n"
        f"<header><h2>SIMPLIFIER FIXTURE {names.token}</h2></header>\n"
        "<nav>Home &middot; News &middot; About</nav>\n"
        "<main><article><section>\n"
        "<p>Named: caf&eacute; &copy; &laquo;q&raquo; na&iuml;ve &Aring;ngstr&ouml;m 10&deg;C &frac12;</p>\n"
        "<p>UTF-8: café © «q» naïve Ångström 10°C ½</p>\n"
        "<p>Punct: “smart” ‘single’ a—b a–b wait… €5</p>\n"
        "</section></article></main>\n<footer>END OF FIXTURE</footer>\n</body></html>\n"
    ).encode("utf-8")


# #47 slice 5: the image arm's page, served on the ok host at `<segment>/images`. Synthetic,
# drawn here from flat colours (no third-party image). Three WebP images, each a colour the
# lane counts in the page window's crop (run_sheepssl_922.py count_image_pixels):
#   a  `<segment>/img/a.webp`  magenta 160x120, a WebP-only <img> (no classic candidate), so
#      it appears only if the simplifier keeps it and the bridge converts it (JPEG);
#   b  `<segment>/img/b`       cyan 200x100, an extension-less URL that answers image/webp,
#      as CDNs that ignore Accept do (JPEG);
#   c  `<segment>/img/c.webp`  green 120x80 whose left half is transparent (PNG): informative
#      only, it measures how each browser shows a PNG with alpha.
# The page is white, so none of the three colours occurs on it by accident.
IMAGES = {
    "a.webp": ((160, 120), (255, 0, 255), False),
    "b": ((200, 100), (0, 255, 255), False),
    "c.webp": ((120, 80), (0, 160, 0), True),
}


def images_path(names: RunNames) -> str:
    return f"{names.segment()}/images"


def images_title(names: RunNames) -> str:
    return f"SheepSSL images {names.token}"


def images_page(names: RunNames) -> bytes:
    seg = names.segment()
    return (
        "<!DOCTYPE html>\n<html lang=\"en\"><head><meta charset=\"utf-8\">"
        f"<title>{images_title(names)}</title></head>\n"
        "<body bgcolor=\"#ffffff\" text=\"#000000\">\n"
        f"<h3>IMAGES FIXTURE {names.token}</h3>\n"
        f"<p><img src=\"{seg}/img/a.webp\" alt=\"WEBP-A\"> "
        f"<img src=\"{seg}/img/b\" alt=\"WEBP-B\"> "
        f"<img src=\"{seg}/img/c.webp\" alt=\"WEBP-C\"></p>\n"
        "<p>END OF IMAGES</p>\n</body></html>\n"
    ).encode("utf-8")


def image_bytes(name: str) -> bytes:
    """The WebP bytes of IMAGES[name], lossless so the colours arrive exact before conversion."""
    import io

    from PIL import Image, ImageDraw, features

    if not features.check("webp"):
        raise FixtureUnavailable("Pillow here has no WebP encoder: the images arm cannot be served")
    (w, h), colour, alpha = IMAGES[name]
    im = Image.new("RGBA" if alpha else "RGB", (w, h), colour + ((255,) if alpha else ()))
    if alpha:
        ImageDraw.Draw(im).rectangle([0, 0, w // 2 - 1, h - 1], fill=(0, 0, 0, 0))
    buf = io.BytesIO()
    im.save(buf, "WEBP", lossless=True)
    return buf.getvalue()


def images_route(names: RunNames, path: str) -> Optional[tuple[bytes, str]]:
    """(body, content type) for the images page or one of its images; None for any other path."""
    path = path.split("?")[0]
    if path == images_path(names):
        return images_page(names), SIMPLE_CONTENT_TYPE
    prefix = f"{names.segment()}/img/"
    if path.startswith(prefix) and path[len(prefix):] in IMAGES:
        return image_bytes(path[len(prefix):]), "image/webp"
    return None


# ---------------------------------------------------------------- PKI

def openssl_version(binary: str) -> Optional[tuple[int, int]]:
    try:
        out = subprocess.run([binary, "version"], capture_output=True, text=True, timeout=10).stdout
    except (OSError, subprocess.SubprocessError):
        return None
    m = re.match(r"OpenSSL (\d+)\.(\d+)", out)
    return (int(m.group(1)), int(m.group(2))) if m else None


def find_openssl() -> str:
    """An OpenSSL >= 3.4 (for `x509 -not_before/-not_after`); LibreSSL is refused."""
    env = os.environ.get("NS_SHEEPSSL_E2E_OPENSSL")
    candidates = [env] if env else [*OPENSSL_CANDIDATES, shutil.which("openssl") or ""]
    for cand in candidates:
        if cand and Path(cand).is_file():
            version = openssl_version(cand)
            if version and version >= (3, 4):
                return cand
    raise FixtureUnavailable("no OpenSSL >= 3.4 found (set NS_SHEEPSSL_E2E_OPENSSL)")


def _stamp(dt: datetime) -> str:
    return dt.strftime("%Y%m%d%H%M%SZ")


@dataclass
class Pki:
    """A throwaway CA and one leaf per local arm, in a private 0700 directory.

    Keys never leave `root`; the caller deletes it. Receipts record fingerprints only.
    """
    root: Path
    ca_pem: Path
    leaves: dict  # arm -> (cert_pem, key_pem)
    ca_sha256: str

    @classmethod
    def create(cls, root: Path, names: RunNames, *, openssl: Optional[str] = None,
               now: Optional[datetime] = None) -> "Pki":
        openssl = openssl or find_openssl()
        root.mkdir(mode=0o700, parents=True, exist_ok=True)
        os.chmod(root, 0o700)
        now = now or datetime.now(timezone.utc)
        nb, na = _stamp(now - timedelta(days=1)), _stamp(now + timedelta(days=2))

        def run(*args: str) -> None:
            proc = subprocess.run([openssl, *args], capture_output=True, text=True, timeout=60, cwd=root)
            if proc.returncode != 0:
                raise FixtureUnavailable(f"openssl {args[0]} failed: {proc.stderr.strip()[:300]}")

        run("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", "ca.key", "-out", "ca.pem",
            "-subj", f"/CN=SheepSSL e2e CA {names.token}", "-days", "2",
            "-addext", "basicConstraints=critical,CA:TRUE", "-addext", "keyUsage=critical,keyCertSign,cRLSign")
        leaves = {}
        plan = {
            "ok": (names.host("ok"), nb, na),
            "expired": (names.host("expired"), "20200101000000Z", "20200201000000Z"),
            "wronghost": (names.wrong_name(), nb, na),
        }
        for arm, (cn, start, end) in plan.items():
            (root / f"{arm}.ext").write_text(
                f"subjectAltName=DNS:{cn}\nextendedKeyUsage=serverAuth\nbasicConstraints=CA:FALSE\n")
            run("req", "-new", "-newkey", "rsa:2048", "-nodes", "-keyout", f"{arm}.key", "-out", f"{arm}.csr",
                "-subj", f"/CN={cn}")
            run("x509", "-req", "-in", f"{arm}.csr", "-CA", "ca.pem", "-CAkey", "ca.key", "-out", f"{arm}.pem",
                "-extfile", f"{arm}.ext", "-not_before", start, "-not_after", end)
            leaves[arm] = (root / f"{arm}.pem", root / f"{arm}.key")
        host = names.host("untrusted")
        run("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", "untrusted.key", "-out", "untrusted.pem",
            "-subj", f"/CN={host}", "-addext", f"subjectAltName=DNS:{host}", "-days", "2")
        leaves["untrusted"] = (root / "untrusted.pem", root / "untrusted.key")
        for key in root.glob("*.key"):
            os.chmod(key, 0o600)
        der = ssl.PEM_cert_to_DER_cert((root / "ca.pem").read_text())
        return cls(root, root / "ca.pem", leaves, hashlib.sha256(der).hexdigest())

    def receipt(self) -> dict:
        out = {"ca_sha256": self.ca_sha256, "leaves": {}}
        for arm, (cert, _key) in self.leaves.items():
            der = ssl.PEM_cert_to_DER_cert(cert.read_text())
            out["leaves"][arm] = hashlib.sha256(der).hexdigest()
        return out


# ---------------------------------------------------------------- servers

def is_loopback(addr: str) -> bool:
    try:
        ip = ipaddress.ip_address(addr.split("%")[0])
    except ValueError:
        return False
    if ip.version == 6 and ip.ipv4_mapped is not None:
        ip = ip.ipv4_mapped
    return ip.is_loopback


class _Receipts:
    def __init__(self, path: Optional[Path]):
        self.path = path
        self.rows: list[dict] = []
        self.lock = threading.Lock()

    def add(self, row: dict) -> None:
        row = {**row, "time": time.time()}
        with self.lock:
            self.rows.append(row)
            if self.path is not None:
                with self.path.open("a") as stream:
                    stream.write(json.dumps(row) + "\n")

    def snapshot(self) -> list[dict]:
        with self.lock:
            return [dict(r) for r in self.rows]


def _read_head(conn) -> bytes:
    head = b""
    while b"\r\n\r\n" not in head and len(head) < HEAD_LIMIT:
        chunk = conn.recv(4096)
        if not chunk:
            break
        head += chunk
    return head


def _parse_head(head: bytes) -> tuple[str, str, str]:
    lines = head.split(b"\r\n")
    parts = lines[0].decode("latin-1").split(" ")
    method, path = (parts[0], parts[1]) if len(parts) >= 2 else ("", "")
    host = ""
    for line in lines[1:]:
        k, _, v = line.decode("latin-1").partition(":")
        if k.strip().lower() == "host":
            host = v.strip()
    return method, path, host


def _respond(conn, body: Optional[bytes], content_type: str = "text/html") -> tuple[int, bool, Optional[str]]:
    status = 200 if body is not None else 404
    payload = body if body is not None else b"not found\r\n"
    reason = "OK" if status == 200 else "Not Found"
    head = (f"HTTP/1.0 {status} {reason}\r\nContent-Type: {content_type}\r\nContent-Length: {len(payload)}\r\n"
            "Cache-Control: no-store\r\nPragma: no-cache\r\nConnection: close\r\n\r\n").encode("ascii")
    try:
        conn.sendall(head + payload)
        return status, True, None
    except OSError as exc:
        return status, False, str(exc)


class TlsFixture:
    """HTTPS on `port` for the four local arms, choosing the leaf by SNI.

    The bridge's upstream sends SNI = the guest's Host name, so `ok-<t>` gets the valid
    leaf, `expired-<t>` the expired one, `wronghost-<t>` a leaf for another name and
    `untrusted-<t>` a self-signed one. An unknown SNI is refused with `unrecognized_name`.
    Rows: `tls-accept`, `tls-failed`, `request`, `refused-peer`, `no-request`.
    """

    def __init__(self, names: RunNames, pki: Pki, *, port: int = 443,
                 addresses: tuple[str, ...] = ("0.0.0.0", "::"), receipts: Optional[Path] = None,
                 peer_allowed: Callable[[str], bool] = is_loopback):
        self.names = names
        self.receipts = _Receipts(receipts)
        self.peer_allowed = peer_allowed
        self.contexts = {}
        for arm, (cert, key) in pki.leaves.items():
            ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            ctx.load_cert_chain(str(cert), str(key))
            self.contexts[names.host(arm)] = ctx
        self.default = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        self.default.load_cert_chain(*map(str, pki.leaves["ok"]))
        self.default.sni_callback = self._sni
        self.listeners: list[socket.socket] = []
        errors = []
        for addr in addresses:
            fam = socket.AF_INET6 if ":" in addr else socket.AF_INET
            s = socket.socket(fam, socket.SOCK_STREAM)
            s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            if fam == socket.AF_INET6:
                s.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_V6ONLY, 1)
            try:
                s.bind((addr, port))
                s.listen(32)
            except OSError as exc:
                s.close()
                errors.append(f"{addr}:{port}: {exc}")
                continue
            if port == 0:
                port = s.getsockname()[1]
            self.listeners.append(s)
        if not self.listeners:
            raise FixtureUnavailable("cannot bind the HTTPS fixture: " + "; ".join(errors))
        self.port = port
        self.bind_errors = errors
        self._stop = threading.Event()
        self._threads: list[threading.Thread] = []

    def _sni(self, sslobj, server_name, _ctx):
        ctx = self.contexts.get((server_name or "").lower())
        sslobj.sheepssl_sni = server_name
        if ctx is None:
            return ssl.ALERT_DESCRIPTION_UNRECOGNIZED_NAME
        sslobj.context = ctx
        return None

    def _serve(self, raw: socket.socket, peer: str) -> None:
        with raw:
            if not self.peer_allowed(peer):
                self.receipts.add({"event": "refused-peer", "loopback": False})
                return
            raw.settimeout(20)
            try:
                conn = self.default.wrap_socket(raw, server_side=True)
            except (ssl.SSLError, OSError) as exc:
                self.receipts.add({"event": "tls-failed", "error": str(exc)[:200]})
                return
            sni = getattr(conn, "sheepssl_sni", None)
            self.receipts.add({"event": "tls-accept", "sni": sni, "version": conn.version()})
            try:
                head = _read_head(conn)
            except (ssl.SSLError, OSError) as exc:
                head, err = b"", str(exc)[:200]
            else:
                err = None
            if not head:
                self.receipts.add({"event": "no-request", "sni": sni, "error": err})
                return
            method, path, host = _parse_head(head)
            arm = self.names.arm_for_host(host)
            body = page(self.names, arm) if arm and path.split("?")[0] == self.names.path(arm) else None
            content_type = "text/html"
            if arm == "ok" and path.split("?")[0] == simple_path(self.names):
                body, content_type = simple_page(self.names), SIMPLE_CONTENT_TYPE
            if arm == "ok" and (routed := images_route(self.names, path)) is not None:
                body, content_type = routed
            if path == "/health":
                body = b"health\n"
            status, sent, error = _respond(conn, body, content_type)
            self.receipts.add({"event": "request", "sni": sni, "host": host, "method": method, "path": path,
                               "arm": arm, "status": status, "response_sent": sent, "response_error": error,
                               "bytes": len(body) if body else 0,
                               "body_sha256": hashlib.sha256(body).hexdigest() if body else None})

    def _accept_loop(self, listener: socket.socket) -> None:
        listener.settimeout(0.2)
        while not self._stop.is_set():
            try:
                raw, addr = listener.accept()
            except socket.timeout:
                continue
            except OSError:
                return
            threading.Thread(target=self._serve, args=(raw, addr[0]), daemon=True).start()

    def __enter__(self) -> "TlsFixture":
        for listener in self.listeners:
            t = threading.Thread(target=self._accept_loop, args=(listener,), daemon=True)
            t.start()
            self._threads.append(t)
        return self

    def __exit__(self, *_exc) -> None:
        self._stop.set()
        for t in self._threads:
            t.join(timeout=3)
        for listener in self.listeners:
            listener.close()

    def rows(self) -> list[dict]:
        return self.receipts.snapshot()

    def health(self, ca_pem: Path) -> None:
        """Verify the ok leaf end to end on the host, trusting only this run's CA."""
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
        ctx.load_verify_locations(cafile=str(ca_pem))
        host = self.names.host("ok")
        with socket.create_connection(("127.0.0.1", self.port), timeout=5) as raw:
            with ctx.wrap_socket(raw, server_hostname=host) as conn:
                conn.sendall(f"GET /health HTTP/1.0\r\nHost: {host}\r\n\r\n".encode("ascii"))
                reply = b""
                while chunk := conn.recv(4096):
                    reply += chunk
        if not reply.startswith(b"HTTP/1.0 200") or not reply.endswith(b"health\n"):
            raise FixtureUnavailable(f"HTTPS fixture health check failed: {reply[:80]!r}")


class PlainFixture:
    """Plain HTTP control on 127.0.0.1:<ephemeral>; the guest reaches it as 10.0.2.2:<port>."""

    def __init__(self, names: RunNames, *, receipts: Optional[Path] = None):
        self.names = names
        self.receipts = _Receipts(receipts)
        self.path = names.path("plain")
        self.title = names.title("plain")
        self.body = (f"<HTML><HEAD><TITLE>{self.title}</TITLE></HEAD><BODY><H1>PLAIN HTTP OK</H1>"
                     f"<H2>RUN {names.token}</H2></BODY></HTML>\r\n").encode("ascii")
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(16)
        self.port = self.sock.getsockname()[1]
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._loop, daemon=True)

    def _loop(self) -> None:
        self.sock.settimeout(0.2)
        while not self._stop.is_set():
            try:
                raw, _addr = self.sock.accept()
            except socket.timeout:
                continue
            except OSError:
                return
            with raw:
                raw.settimeout(20)
                try:
                    head = _read_head(raw)
                except OSError:
                    head = b""
                if not head:
                    continue
                method, path, host = _parse_head(head)
                body = self.body if path == self.path else (b"health\n" if path == "/health" else None)
                status, sent, error = _respond(raw, body)
                self.receipts.add({"event": "request", "host": host, "method": method, "path": path,
                                   "status": status, "response_sent": sent, "response_error": error})

    def __enter__(self) -> "PlainFixture":
        self._thread.start()
        return self

    def __exit__(self, *_exc) -> None:
        self._stop.set()
        self._thread.join(timeout=3)
        self.sock.close()

    def rows(self) -> list[dict]:
        return self.receipts.snapshot()


def private_dir(parent: Path, prefix: str) -> Path:
    """A fresh 0700 directory (mkdtemp) for keys or the bridge state."""
    parent.mkdir(parents=True, exist_ok=True)
    return Path(tempfile.mkdtemp(prefix=prefix, dir=parent))
