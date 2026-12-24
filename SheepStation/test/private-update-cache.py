"""Exercise the private disc channel using a disposable loopback certificate."""

import hashlib
import http.server
import os
import pathlib
import ssl
import subprocess
import tempfile
import threading

base = pathlib.Path(__file__).resolve().parents[1]
image = (pathlib.Path(os.environ["SHEEP_UPDATES_IMAGE"])).read_bytes()


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        code = {"/redirect": 302, "/missing": 404}.get(self.path, 200)
        data = {
            "/short": image[:-1],
            "/oversize": image + b"x",
            "/corrupt": image[:-1] + bytes([image[-1] ^ 1]),
        }.get(self.path, image)
        self.send_response(code)
        if code == 302:
            self.send_header("Location", "/valid")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        try:
            self.wfile.write(data)
        except OSError:
            pass


with tempfile.TemporaryDirectory() as tmp:
    cert = tmp + "/cert.pem"
    key = tmp + "/key.pem"
    subprocess.run(
        [
            "openssl",
            "req",
            "-x509",
            "-newkey",
            "rsa:2048",
            "-nodes",
            "-days",
            "1",
            "-subj",
            "/CN=127.0.0.1",
            "-addext",
            "subjectAltName=IP:127.0.0.1",
            "-out",
            cert,
            "-keyout",
            key,
        ],
        check=True,
    )
    server = http.server.HTTPServer(("127.0.0.1", 0), Handler)
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(cert, key)
    server.socket = ctx.wrap_socket(server.socket, server_side=True)
    threading.Thread(target=server.serve_forever, daemon=True).start()

    os.environ.update(
        SHEEP_TEST_LOOPBACK_CA=cert,
        SHEEPSTATION_UPDATES_URL="https://127.0.0.1:" + str(server.server_port),
        SHEEPSTATION_UPDATES_SHA256=hashlib.sha256(image).hexdigest(),
    )
    subprocess.run(
        ["cargo", "test", "--offline", "--locked", "-p", "sheepstation-core", "--lib", "check_loopback_disc", "--", "--ignored"],
        cwd=base / "src-tauri",
        check=True,
    )
