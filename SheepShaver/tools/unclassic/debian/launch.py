#!/usr/bin/env python3
"""Direct-kernel QEMU launcher and package daemon client for the Debian 13 appliance."""

from __future__ import annotations

import argparse
import base64
from contextlib import ExitStack
import json
from pathlib import Path
import select
import socket
import struct
import subprocess as sp
import sys
import tempfile
import time

MUX_HEADER = struct.Struct(">HIHI")
MUX_FLAG_HELLO = 0x0040
MAX_MUX_FRAME = 1024 * 1024


class PkgdError(RuntimeError):
    """Raised when uc-pkgd returns an error response or malformed reply."""


def build_qemu_args(
    *,
    disk: Path,
    kernel: Path,
    initrd: Path,
    root_uuid: str,
    mux_socket: Path,
    pkg_socket: Path,
    net_fd: int | None = None,
    audio: bool = True,
    ram_mb: int = 1536,
    cpus: int = 4,
    accel: str | None = None,
    platform: str | None = None,
) -> list[str]:
    plat = platform or sys.platform
    eff_accel = accel or ("hvf" if plat == "darwin" else "tcg")
    cpu_arg = "host" if eff_accel in {"hvf", "kvm"} else "max"

    cmd = [
        "qemu-system-aarch64",
        "-machine", "virt",
        "-accel", eff_accel,
        "-cpu", cpu_arg,
        "-smp", str(cpus),
        "-m", str(ram_mb),
        "-kernel", str(kernel),
        "-initrd", str(initrd),
        "-append", f"root=UUID={root_uuid} rw console=ttyAMA0 rootwait quiet discard=unmap",
        "-drive", f"file={disk},if=none,id=root0,format=qcow2,discard=unmap,detect-zeroes=unmap",
        "-device", "virtio-scsi-pci,id=scsi0",
        "-device", "scsi-hd,drive=root0,scsi-id=0,lun=0",
        "-device", "virtio-serial-pci,id=vser0",
        "-chardev", f"socket,id=mux0,path={mux_socket},server=on,wait=off",
        "-device", "virtserialport,chardev=mux0,name=uc.mux",
        "-chardev", f"socket,id=pkg0,path={pkg_socket},server=on,wait=off",
        "-device", "virtserialport,chardev=pkg0,name=uc.pkg",
    ]

    if net_fd is not None:
        cmd.extend([
            "-netdev", f"stream,id=net0,addr.type=fd,addr.str={net_fd}",
            "-device", "virtio-net-pci,netdev=net0",
        ])

    if audio and plat == "darwin":
        # Playback-only host audio per RFC §2.H (microphone capture disabled).
        cmd.extend(["-audiodev", "coreaudio,id=snd0,in.voices=0"])
    else:
        cmd.extend(["-audiodev", "none,id=snd0"])
    cmd.extend(["-device", "virtio-sound-pci,audiodev=snd0,streams=1"])
    cmd.extend(["-display", "none", "-serial", "stdio"])
    return cmd


class PkgdClient:
    """Line-delimited JSON RPC client for uc-pkgd over AF_UNIX."""

    def __init__(self, sock_path: Path | str, timeout_s: float = 30.0):
        self.sock_path = str(sock_path)
        self.timeout_s = timeout_s
        self._seq = 0

    def request(self, op: str, timeout_s: float | None = None, **fields) -> dict:
        self._seq += 1
        req_id = f"py-{self._seq}"
        payload = {"id": req_id, "op": op, **fields}
        eff_timeout = self.timeout_s if timeout_s is None else timeout_s
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
            s.settimeout(eff_timeout)
            s.connect(self.sock_path)
            s.sendall((json.dumps(payload, separators=(",", ":")) + "\n").encode("utf-8"))
            f = s.makefile("rb")
            line = f.readline()
            if not line:
                raise PkgdError(f"EOF waiting for uc-pkgd reply to {op}")
        resp = json.loads(line.decode("utf-8"))
        if not resp.get("ok"):
            raise PkgdError(resp.get("error") or f"uc-pkgd {op} failed")
        return resp

    def hello(self) -> dict:
        return self.request("hello")

    def list_installed(self) -> list[dict]:
        return self.request("list-installed").get("apps") or []

    def search(self, query: str) -> list[dict]:
        return self.request("search", query=query, timeout_s=120.0).get("results") or []

    def install(self, flatpak_id: str, remote: str = "flathub", timeout_s: float = 600.0) -> dict:
        return self.request("install", flatpak_id=flatpak_id, remote=remote, timeout_s=timeout_s)

    def uninstall(self, flatpak_id: str, timeout_s: float = 180.0) -> dict:
        return self.request("uninstall", flatpak_id=flatpak_id, timeout_s=timeout_s)

    def harden_all(self) -> list[str]:
        return self.request("harden-all", timeout_s=120.0).get("hardened") or []

    def fstrim(self) -> str:
        return self.request("fstrim", timeout_s=120.0).get("output") or ""


def _read_exact(sock: socket.socket, n: int, deadline: float) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        rem = deadline - time.monotonic()
        if rem <= 0:
            raise TimeoutError(f"Timed out reading {n} bytes from mux socket")
        sock.settimeout(rem)
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError("Mux socket closed before full frame")
        buf.extend(chunk)
    return bytes(buf)


def wait_mux_hello(mux_sock: Path, timeout_s: float = 60.0) -> tuple[socket.socket, bytes]:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        if mux_sock.exists():
            break
        time.sleep(0.1)
    else:
        raise TimeoutError(f"Mux socket {mux_sock} did not appear")

    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    try:
        while time.monotonic() < deadline:
            try:
                s.connect(str(mux_sock))
                break
            except OSError:
                time.sleep(0.1)
        else:
            raise TimeoutError(f"Could not connect to mux socket {mux_sock}")

        hdr = _read_exact(s, MUX_HEADER.size, deadline)
        ch, epoch, flags, length = MUX_HEADER.unpack(hdr)
        if length > MAX_MUX_FRAME:
            raise RuntimeError(f"Mux hello length out of bounds: {length}")
        payload = _read_exact(s, length, deadline) if length > 0 else b""
        if ch != 0 or epoch != 0 or (flags & MUX_FLAG_HELLO) == 0:
            raise RuntimeError(
                f"Expected MUX_HELLO on channel 0, got ch={ch} epoch={epoch} flags={flags:#x}"
            )
        return s, payload
    except Exception:
        s.close()
        raise


def wait_pkgd_hello(pkg_sock: Path, timeout_s: float = 60.0) -> dict:
    deadline = time.monotonic() + timeout_s
    last_err: Exception | None = None
    client = PkgdClient(pkg_sock, timeout_s=10.0)
    while time.monotonic() < deadline:
        if pkg_sock.exists():
            try:
                return client.hello()
            except Exception as err:
                last_err = err
        time.sleep(0.25)
    raise TimeoutError(f"uc-pkgd failed to answer hello within {timeout_s}s: {last_err}")


def _cleanup_proc(proc: sp.Popen) -> None:
    if proc.poll() is not None:
        return
    proc.terminate()
    try:
        proc.wait(timeout=3)
    except sp.TimeoutExpired:
        proc.kill()
        try:
            proc.wait(timeout=3)
        except sp.TimeoutExpired:
            pass


class DebianAppliance:
    """Managed lifecycle wrapper around QEMU + uc-egress for the Debian 13 appliance."""

    def __init__(
        self,
        appliance_dir: Path,
        build_dir: Path,
        *,
        audio: bool = False,
        online: bool = True,
        ram_mb: int = 1536,
        cpus: int = 4,
        accel: str | None = None,
        console_log: Path | None = None,
    ):
        self.appliance_dir = appliance_dir
        self.build_dir = build_dir
        self.audio = audio
        self.online = online
        self.ram_mb = ram_mb
        self.cpus = cpus
        self.accel = accel
        self.console_log = console_log
        self._stack = ExitStack()
        self.mux_socket: Path | None = None
        self.pkg_socket: Path | None = None
        self.mux_conn: socket.socket | None = None
        self.mux_hello: bytes = b""
        self.pkg_hello: dict = {}
        self.qemu_proc: sp.Popen | None = None
        self.egress_proc: sp.Popen | None = None
        self.egress_stderr: str = ""

    def __enter__(self) -> DebianAppliance:
        meta = json.loads((self.appliance_dir / "metadata.json").read_text())
        disk = self.appliance_dir / "appliance.qcow2"
        kernel = self.appliance_dir / "vmlinuz"
        initrd = self.appliance_dir / "initrd.img"
        for required in (disk, kernel, initrd):
            if not required.is_file():
                raise FileNotFoundError(f"Missing Debian appliance artifact: {required}")

        sock_dir = Path(self._stack.enter_context(tempfile.TemporaryDirectory(prefix="ucdeb")))
        self.mux_socket = sock_dir / "uc.mux"
        self.pkg_socket = sock_dir / "uc.pkg"

        pass_fds: list[int] = []
        net_fd: int | None = None
        if self.online:
            egress_bin = self.build_dir / "uc-egress"
            if not egress_bin.is_file():
                raise FileNotFoundError(f"Missing {egress_bin}")
            egress_sock, qemu_net_sock = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
            self._stack.enter_context(egress_sock)
            self._stack.enter_context(qemu_net_sock)
            self.egress_proc = self._stack.enter_context(
                sp.Popen(
                    [str(egress_bin), "--fd", str(egress_sock.fileno())],
                    pass_fds=(egress_sock.fileno(),),
                    stdin=sp.DEVNULL,
                    stdout=sp.DEVNULL,
                    stderr=sp.PIPE,
                    start_new_session=True,
                )
            )
            self._stack.callback(_cleanup_proc, self.egress_proc)
            egress_sock.close()
            net_fd = qemu_net_sock.fileno()
            pass_fds.append(net_fd)

        cmd = build_qemu_args(
            disk=disk,
            kernel=kernel,
            initrd=initrd,
            root_uuid=meta["root_uuid"],
            mux_socket=self.mux_socket,
            pkg_socket=self.pkg_socket,
            net_fd=net_fd,
            audio=self.audio,
            ram_mb=self.ram_mb,
            cpus=self.cpus,
            accel=self.accel,
        )

        stdout_dest = sp.DEVNULL
        if self.console_log is not None:
            log_f = self._stack.enter_context(self.console_log.open("wb"))
            stdout_dest = log_f

        self.qemu_proc = self._stack.enter_context(
            sp.Popen(
                cmd,
                stdin=sp.PIPE,
                stdout=stdout_dest,
                stderr=sp.STDOUT if self.console_log is not None else sp.DEVNULL,
                pass_fds=tuple(pass_fds),
                start_new_session=True,
            )
        )
        self._stack.callback(_cleanup_proc, self.qemu_proc)
        if net_fd is not None:
            qemu_net_sock.close()

        self.mux_conn, self.mux_hello = wait_mux_hello(self.mux_socket, timeout_s=60.0)
        self._stack.enter_context(self.mux_conn)
        self.pkg_hello = wait_pkgd_hello(self.pkg_socket, timeout_s=60.0)
        return self

    def run_serial_command(self, cmd: str, marker: str, timeout_s: float = 30.0) -> str:
        """Execute a diagnostic shell command over the serial console and wait for marker."""
        if self.qemu_proc is None or self.qemu_proc.stdin is None or self.console_log is None:
            raise RuntimeError("Serial commands require console_log and active QEMU process")
        start_offset = self.console_log.stat().st_size if self.console_log.exists() else 0
        self.qemu_proc.stdin.write(b"\n")
        self.qemu_proc.stdin.flush()
        auth_deadline = time.monotonic() + 8.0
        sent_user = False
        sent_pass = False
        while time.monotonic() < auth_deadline:
            text = self.console_log.read_bytes()[start_offset:].decode("utf-8", errors="replace")
            if "root@" in text or ":~#" in text:
                break
            if not sent_user and "login:" in text:
                sent_user = True
                self.qemu_proc.stdin.write(b"root\n")
                self.qemu_proc.stdin.flush()
            elif sent_user and not sent_pass and "Password:" in text:
                sent_pass = True
                self.qemu_proc.stdin.write(b"unclassic\n")
                self.qemu_proc.stdin.flush()
            time.sleep(0.15)
        cmd_offset = self.console_log.stat().st_size if self.console_log.exists() else 0
        payload = f"{cmd} && echo {marker}\n".encode("utf-8")
        self.qemu_proc.stdin.write(payload)
        self.qemu_proc.stdin.flush()
        deadline = time.monotonic() + timeout_s
        while time.monotonic() < deadline:
            data = self.console_log.read_bytes()[cmd_offset:].decode("utf-8", errors="replace")
            if marker in data:
                return data
            time.sleep(0.2)
        raise TimeoutError(f"Serial command timed out waiting for {marker}")

    def __exit__(self, exc_type, exc, tb) -> None:
        try:
            if self.qemu_proc is not None and self.qemu_proc.poll() is None:
                if self.qemu_proc.stdin is not None:
                    try:
                        self.qemu_proc.stdin.write(b"\nroot\npoweroff\n")
                        self.qemu_proc.stdin.flush()
                    except OSError:
                        pass
                try:
                    self.qemu_proc.wait(timeout=20)
                except sp.TimeoutExpired:
                    self.qemu_proc.terminate()
                    try:
                        self.qemu_proc.wait(timeout=5)
                    except sp.TimeoutExpired:
                        self.qemu_proc.kill()
            if self.egress_proc is not None:
                if self.egress_proc.poll() is None:
                    self.egress_proc.terminate()
                try:
                    _, err_bytes = self.egress_proc.communicate(timeout=5)
                    self.egress_stderr = (err_bytes or b"").decode("utf-8", errors="replace")
                except sp.TimeoutExpired:
                    self.egress_proc.kill()
        finally:
            self._stack.close()


def headless_verify(appliance_dir: Path, build_dir: Path, flatpak_id: str = "org.gnome.Calculator") -> None:
    log_path = appliance_dir / "verify-console.log"
    with DebianAppliance(
        appliance_dir,
        build_dir,
        audio=False,
        online=True,
        console_log=log_path,
    ) as vm:
        hello_str = vm.mux_hello.decode("utf-8", errors="replace").strip()
        print(f"MUX_HELLO={hello_str}")
        print(f"PKGD_HELLO={json.dumps(vm.pkg_hello, sort_keys=True)}")
        if "debian 13" not in (vm.pkg_hello.get("distro") or ""):
            raise RuntimeError(f"Expected debian 13 distro, got {vm.pkg_hello}")
        if not vm.pkg_hello.get("zram_active"):
            raise RuntimeError(f"Expected zram_active=true, got {vm.pkg_hello}")
        if not vm.pkg_hello.get("audio_ready"):
            raise RuntimeError(f"Expected audio_ready=true, got {vm.pkg_hello}")
        if "flathub" not in (vm.pkg_hello.get("flatpak_remotes") or []):
            raise RuntimeError(f"Expected flathub remote, got {vm.pkg_hello}")

        client = PkgdClient(vm.pkg_socket, timeout_s=600.0)
        install_resp = client.install(flatpak_id)
        png_b64 = install_resp.get("icon_png_base64") or ""
        svg_b64 = install_resp.get("icon_svg_base64") or ""
        png_raw = base64.b64decode(png_b64) if png_b64 else b""
        svg_raw = base64.b64decode(svg_b64) if svg_b64 else b""
        if png_raw.startswith(b"\x89PNG\r\n\x1a\n"):
            icon_kind, icon_len = "png", len(png_raw)
        elif b"<svg" in svg_raw:
            icon_kind, icon_len = "svg", len(svg_raw)
        else:
            raise RuntimeError(
                f"Expected PNG or SVG icon for {flatpak_id}, png={len(png_raw)} svg={len(svg_raw)}"
            )
        print(
            f"FLATPAK_INSTALL ok app_id={install_resp.get('app_id')} "
            f"icon_kind={icon_kind} icon_bytes={icon_len}"
        )

        # Verify RFC §3.4 system override strip list, ALSA virtio-snd card, systemd services, and uc-egress block on link-local/private IP.
        serial_out = vm.run_serial_command(
            f"flatpak override --system --show {flatpak_id} && "
            "systemctl is-active unclassic-audio unclassic-sessiond unclassic-pkgd && "
            "grep -i virtio /proc/asound/cards && "
            "(timeout 3 bash -c '</dev/tcp/169.254.169.254/80' 2>/dev/null && exit 1 || echo PRIVATE_EGRESS_BLOCKED)",
            marker="__UC_VERIFY_DONE__",
            timeout_s=45.0,
        )
        if "PRIVATE_EGRESS_BLOCKED" not in serial_out:
            raise RuntimeError(f"Expected PRIVATE_EGRESS_BLOCKED in:\n{serial_out}")
        for required_flag in (
            "!host",
            "!home",
            "!host-os",
            "!host-etc",
            "!all",
            "!devel",
            "!session-bus",
            "!system-bus",
            "!x11",
            "!fallback-x11",
            "org.freedesktop.Flatpak=none",
            "wayland",
            "pulseaudio",
            "xdg-config/gtk-3.0:ro",
            "xdg-config/gtk-4.0:ro",
            "FREETYPE_PROPERTIES=truetype:interpreter-version=35",
        ):
            if required_flag not in serial_out:
                raise RuntimeError(f"Missing override/property {required_flag!r} in:\n{serial_out}")
        print("FLATPAK_OVERRIDES_VERIFIED=1")

        # Test uninstall cleans up cleanly + fstrim succeeds.
        client.uninstall(flatpak_id)
        trim_out = client.fstrim()
        print(f"FSTRIM_OK={trim_out!r}")

    if vm.egress_stderr:
        print(vm.egress_stderr.strip())
    if "blocked_tcp=0" in vm.egress_stderr or "blocked_tcp=" not in vm.egress_stderr:
        raise RuntimeError(f"Expected non-zero blocked_tcp in uc-egress stats: {vm.egress_stderr!r}")
    print("DEBIAN13_HEADLESS_VERIFY_PASS=1")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--appliance", required=True, type=Path, help="Provisioned Debian appliance dir")
    parser.add_argument("--build", required=True, type=Path, help="Build dir with uc-egress")
    parser.add_argument("--headless-verify", action="store_true", help="Run full Debian 13 + Flathub verification")
    parser.add_argument("--flatpak-id", default="org.gnome.Calculator")
    parser.add_argument("--gui", action="store_true", help="Boot appliance with CoreAudio sound enabled until Ctrl-C")
    args = parser.parse_args()

    if args.headless_verify:
        headless_verify(args.appliance, args.build, flatpak_id=args.flatpak_id)
        return 0

    log_path = args.appliance / "runtime-console.log"
    with DebianAppliance(
        args.appliance,
        args.build,
        audio=args.gui,
        online=True,
        console_log=log_path,
    ) as vm:
        print(f"READY mux={vm.mux_socket} pkg={vm.pkg_socket} pkgd={vm.pkg_hello}")
        while vm.qemu_proc is not None and vm.qemu_proc.poll() is None:
            select.select([], [], [], 0.5)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
