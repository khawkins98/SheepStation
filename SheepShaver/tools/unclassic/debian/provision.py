#!/usr/bin/env python3
"""Provision a pinned Debian 13 (trixie) arm64 minimal appliance image for Unclassic."""

from __future__ import annotations

import argparse
from contextlib import ExitStack
import fcntl
import hashlib
import io
import json
import os
from pathlib import Path
import pty
import select
import shutil
import socket
import subprocess as sp
import sys
import tarfile
import time
import urllib.request

DEBIAN_IMAGE_URL = (
    "https://cloud.debian.org/images/cloud/trixie/latest/debian-13-nocloud-arm64.qcow2"
)
DEBIAN_IMAGE_SHA512 = (
    "a5a1e27abe0f8cfca60124022451653565b9a7aed04ba1fa9518eea9bb8bd217"
    "1471d178f7f332bf4cc7c9a2ada3b79170b35a86c130e5c48e5d4398f42fcaf5"
)
DEBIAN_DEFAULT_DISK_SIZE = "8G"
DEFAULT_CACHE_DIR = Path.home() / "Library" / "Caches" / "SheepStation" / "debian"
UEFI_CODE_CANDIDATES = (
    Path("/opt/homebrew/share/qemu/edk2-aarch64-code.fd"),
    Path("/usr/share/AAVMF/AAVMF_CODE.fd"),
)

REQUIRED_APPLIANCE_BINS = (
    "uc-mux",
    "uc-pkgd",
    "uc-print",
    "terminal",
    "volume",
    "Notes-1",
    "Notes-2",
)

SHEEPSTATION_PDF_PPD = """\
*PPD-Adobe: "4.3"
*FormatVersion: "4.3"
*FileVersion: "1.0"
*LanguageVersion: English
*LanguageEncoding: ISOLatin1
*PCFileName: "SSPDF.PPD"
*Manufacturer: "SheepStation"
*Product: "(SheepStation PDF Printer)"
*ModelName: "SheepStation PDF Printer"
*ShortNickName: "SheepStation PDF Printer"
*NickName: "SheepStation PDF Printer"
*PSVersion: "(3010.000) 0"
*ColorDevice: True
*DefaultColorSpace: RGB
*FileSystem: False
*Throughput: "1"
*cupsManualCopies: False
*cupsFilter2: "application/pdf application/pdf 0 -"
*DefaultPageSize: Letter
*PageSize Letter/US Letter: "<</PageSize[612 792]>>setpagedevice"
*PageSize A4/A4: "<</PageSize[595 842]>>setpagedevice"
*DefaultImageableArea: Letter
*ImageableArea Letter/US Letter: "0 0 612 792"
*ImageableArea A4/A4: "0 0 595 842"
*DefaultPaperDimension: Letter
*PaperDimension Letter/US Letter: "612 792"
*PaperDimension A4/A4: "595 842"
"""

INITIAL_MANIFEST = {
    "apps": {
        "firefox": {
            "executable": "/usr/bin/firefox-esr",
            "args": ["-no-remote", "-profile", "{HOME}/profile"],
            "package": "firefox-esr",
        },
        "geany": {
            "executable": "/usr/bin/geany",
            "package": "geany",
        },
    }
}

ZRAM_GENERATOR_CONF = """\
[zram0]
zram-size = ram / 2
compression-algorithm = zstd
swap-priority = 100
"""

NETWORK_DHCP_CONF = """\
[Match]
Name=en* eth*

[Network]
DHCP=ipv4
"""

UDEV_VIRTIO_PORTS_RULES = """\
KERNEL=="vport*", ATTR{name}=="?*", SYMLINK+="virtio-ports/$attr{name}"
KERNEL=="vport*", ATTR{name}=="uc.audio", GROUP="audio", MODE="0660"
"""

PIPEWIRE_PULSE_UNCLASSIC_CONF = """\
pulse.properties = {
    server.address = [
        "unix:/run/unclassic-audio/pulse-native"
    ]
}
"""

AUDIO_LAUNCH_SCRIPT = """\
#!/bin/sh
set -eu
mkdir -p /run/unclassic-audio
export XDG_RUNTIME_DIR=/run/unclassic-audio
export PIPEWIRE_RUNTIME_DIR=/run/unclassic-audio

pipewire &
PW_PID=$!

wireplumber &
WP_PID=$!

pipewire-pulse &
PWP_PID=$!

BRIDGE_PID=""

cleanup() {
    kill "${BRIDGE_PID:-}" "${PWP_PID:-}" "${WP_PID:-}" "${PW_PID:-}" 2>/dev/null || true
    wait || true
}
trap cleanup INT TERM EXIT

i=0
while [ "$i" -lt 50 ]; do
    if [ -S /run/unclassic-audio/pulse-native ] && [ -S /run/unclassic-audio/pipewire-0 ]; then
        chmod 0666 /run/unclassic-audio/pulse-native /run/unclassic-audio/pipewire-0 || true
        break
    fi
    sleep 0.1
    i=$((i + 1))
done

if [ -w /dev/virtio-ports/uc.audio ] && [ ! -e /proc/asound/card0 ]; then
    (
        while [ -w /dev/virtio-ports/uc.audio ]; do
            pw-cat --record --target=auto_null --latency=20ms \
                --rate=48000 --channels=2 --format=s16 --raw - \
                >/dev/virtio-ports/uc.audio 2>/dev/null || true
            sleep 0.5
        done
    ) &
    BRIDGE_PID=$!
fi

wait "$PW_PID"
"""

SYSTEMD_UNCLASSIC_AUDIO = """\
[Unit]
Description=Unclassic PipeWire Playback Audio Server
After=sound.target systemd-udevd.service

[Service]
Type=simple
User=ucaudio
Group=audio
RuntimeDirectory=unclassic-audio
RuntimeDirectoryMode=0755
ExecStart=/usr/bin/dbus-run-session -- /usr/local/libexec/unclassic-audio-launch.sh
Restart=on-failure
RestartSec=1

[Install]
WantedBy=multi-user.target
"""

SYSTEMD_UNCLASSIC_SESSIOND = """\
[Unit]
Description=Unclassic Session Multiplexer (uc-mux)
After=systemd-udevd.service local-fs.target unclassic-audio.service

[Service]
Type=simple
RuntimeDirectory=uc-sessions
RuntimeDirectoryMode=0755
ExecStart=/usr/local/bin/uc-mux \\
    --port /dev/virtio-ports/uc.mux \\
    --manifest /etc/unclassic/manifest.json \\
    --sess-root /run/uc-sessions \\
    --homes-root /var/lib/unclassic/homes \\
    --audio-dir /run/unclassic-audio
Restart=on-failure
RestartSec=1

[Install]
WantedBy=multi-user.target
"""

SYSTEMD_UNCLASSIC_PKGD = """\
[Unit]
Description=Unclassic Flatpak Package Daemon (uc-pkgd)
After=systemd-udevd.service local-fs.target network-online.target unclassic-audio.service
Wants=network-online.target

[Service]
Type=simple
ExecStart=/usr/local/bin/uc-pkgd \\
    --listen /dev/virtio-ports/uc.pkg \\
    --manifest /etc/unclassic/manifest.json \\
    --audio-dir /run/unclassic-audio
Restart=on-failure
RestartSec=1

[Install]
WantedBy=multi-user.target
"""

GUEST_PROVISION_SCRIPT = """\
#!/bin/bash
set -euxo pipefail
export DEBIAN_FRONTEND=noninteractive

STAGE=/tmp/uc-stage
mkdir -p "$STAGE"
tar -xf /dev/disk/by-id/virtio-ucpayload -C "$STAGE"

ROOT_DEV=$(findmnt -n -o SOURCE /)
DISK_NAME=$(lsblk -no PKNAME "$ROOT_DEV" | head -n1)
PART_NUM=$(cat "/sys/class/block/$(basename "$ROOT_DEV")/partition")

mkdir -p /etc/systemd/network
install -m 0644 "$STAGE/20-dhcp.network" /etc/systemd/network/20-dhcp.network
systemctl enable --now systemd-networkd systemd-resolved || true
if [ ! -e /etc/resolv.conf ] || [ ! -s /etc/resolv.conf ]; then
    ln -sf /run/systemd/resolve/stub-resolv.conf /etc/resolv.conf
fi

for _i in $(seq 1 30); do
    if ip -4 route show default | grep -q "default"; then
        break
    fi
    sleep 1
done

apt-get update -o Acquire::Retries=3
apt-get install -y --no-install-recommends cloud-guest-utils
growpart "/dev/$DISK_NAME" "$PART_NUM" || true
resize2fs "$ROOT_DEV"

apt-get install -y --no-install-recommends \\
    sway wayvnc flatpak ca-certificates \\
    cups-daemon cups-client \\
    pipewire pipewire-pulse wireplumber pipewire-alsa alsa-utils \\
    systemd-zram-generator dbus-x11 fonts-dejavu-core xkb-data \\
    firefox-esr geany
{extra_3d_install}

install -d -m 0755 /usr/local/bin /usr/local/libexec /usr/lib/cups/backend /etc/unclassic \\
    /var/lib/unclassic/homes /var/lib/uc-sessions \\
    /etc/pipewire/pipewire-pulse.conf.d /etc/udev/rules.d

install -m 0755 "$STAGE/bins/uc-mux" /usr/local/bin/uc-mux
install -m 0755 "$STAGE/bins/uc-pkgd" /usr/local/bin/uc-pkgd
install -m 0700 "$STAGE/bins/uc-print" /usr/lib/cups/backend/unclassic
install -m 0755 "$STAGE/bins/terminal" /usr/bin/unclassic-terminal
install -m 0755 "$STAGE/bins/volume" /usr/bin/unclassic-volume
install -m 0755 "$STAGE/bins/Notes-1" /usr/bin/unclassic-notes-1
install -m 0755 "$STAGE/bins/Notes-2" /usr/bin/unclassic-notes-2
install -m 0755 "$STAGE/unclassic-audio-launch.sh" /usr/local/libexec/unclassic-audio-launch.sh

install -m 0644 "$STAGE/manifest.json" /etc/unclassic/manifest.json
install -m 0644 "$STAGE/platinum.css" /etc/unclassic/platinum.css
install -m 0644 "$STAGE/gtk-settings.ini" /etc/unclassic/gtk-settings.ini
install -m 0644 "$STAGE/user.js" /etc/unclassic/user.js
install -m 0644 "$STAGE/sheepstation-pdf.ppd" /etc/unclassic/sheepstation-pdf.ppd
install -m 0644 "$STAGE/zram-generator.conf" /etc/systemd/zram-generator.conf
install -m 0644 "$STAGE/99-virtio-ports.rules" /etc/udev/rules.d/99-virtio-ports.rules
install -m 0644 "$STAGE/99-unclassic-pulse.conf" /etc/pipewire/pipewire-pulse.conf.d/99-unclassic-pulse.conf
install -m 0644 "$STAGE/unclassic-audio.service" /etc/systemd/system/unclassic-audio.service
install -m 0644 "$STAGE/unclassic-sessiond.service" /etc/systemd/system/unclassic-sessiond.service
install -m 0644 "$STAGE/unclassic-pkgd.service" /etc/systemd/system/unclassic-pkgd.service

if ! id ucaudio >/dev/null 2>&1; then
    useradd --system --home-dir /nonexistent --shell /usr/sbin/nologin --groups audio ucaudio
fi
for idx in $(seq 1 32); do
    uid=$((2000 + idx))
    uname="ucsess${idx}"
    if ! id "$uname" >/dev/null 2>&1; then
        groupadd --gid "$uid" "$uname" || true
        useradd --uid "$uid" --gid "$uid" --no-create-home --home-dir /var/lib/unclassic/homes --shell /usr/sbin/nologin "$uname" || true
    fi
done

flatpak remote-add --system --if-not-exists flathub https://dl.flathub.org/repo/flathub.flatpakrepo

systemctl daemon-reload
systemctl start systemd-zram-setup@zram0.service || true
systemctl enable fstrim.timer unclassic-audio.service unclassic-sessiond.service unclassic-pkgd.service cups.service
systemctl start cups.service || true
lpadmin -p SheepStation_PDF -E -v unclassic:/ -P /etc/unclassic/sheepstation-pdf.ppd || true
lpadmin -d SheepStation_PDF || true
systemctl disable systemd-networkd-wait-online.service 2>/dev/null || true

VMLINUZ=$(ls -1 /boot/vmlinuz-* | sort -V | tail -n1)
INITRD=$(ls -1 /boot/initrd.img-* | sort -V | tail -n1)
ROOT_UUID=$(blkid -s UUID -o value "$ROOT_DEV")
DISTRO_VER=$(. /etc/os-release && printf '%s %s' "$ID" "$VERSION_ID")

EXP=/tmp/uc-export
rm -rf "$EXP"
mkdir -p "$EXP"
cp -L "$VMLINUZ" "$EXP/vmlinuz"
cp -L "$INITRD" "$EXP/initrd.img"
{extra_3d_export}
cat > "$EXP/metadata.json" <<EOF
{"root_uuid": "$ROOT_UUID", "distro": "$DISTRO_VER", "kernel": "$(basename "$VMLINUZ")", "initrd": "$(basename "$INITRD")"}
EOF
tar -cf /dev/disk/by-id/virtio-ucexport -C "$EXP" .

apt-get clean
rm -rf /var/lib/apt/lists/* "$STAGE" "$EXP"
fstrim -av || true
sync
echo "__UC_PROVISION_OK__"
poweroff
"""


def sha512_file(path: Path) -> str:
    h = hashlib.sha512()
    with path.open("rb") as f:
        while True:
            chunk = f.read(1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def exclude_from_timemachine(path: Path, platform: str | None = None, runner=None) -> bool:
    """Exclude VM disk directories/files from macOS Time Machine snapshots."""
    plat = platform or sys.platform
    if plat != "darwin":
        return False
    run = runner or sp.run
    res = run(["tmutil", "addexclusion", str(path)], check=False, capture_output=True)
    return getattr(res, "returncode", 1) == 0


def find_uefi_code() -> Path:
    for candidate in UEFI_CODE_CANDIDATES:
        if candidate.is_file():
            return candidate
    raise FileNotFoundError(
        f"ARM64 UEFI firmware not found in {[str(p) for p in UEFI_CODE_CANDIDATES]}"
    )


def download_debian_image(
    cache_dir: Path,
    url: str = DEBIAN_IMAGE_URL,
    expected_sha512: str = DEBIAN_IMAGE_SHA512,
) -> Path:
    cache_dir.mkdir(parents=True, exist_ok=True)
    dest = cache_dir / "debian-13-nocloud-arm64.qcow2"
    if dest.is_file() and sha512_file(dest) == expected_sha512:
        return dest

    tmp = cache_dir / f".debian-13-download-{os.getpid()}.tmp"
    try:
        req = urllib.request.Request(url, headers={"User-Agent": "Unclassic-Provisioner/1.0"})
        with urllib.request.urlopen(req, timeout=120) as resp, tmp.open("wb") as out:
            shutil.copyfileobj(resp, out, length=1024 * 1024)
        got = sha512_file(tmp)
        if got != expected_sha512:
            raise RuntimeError(
                f"SHA-512 mismatch for {url}: got {got}, want {expected_sha512}"
            )
        os.chmod(tmp, 0o644)
        tmp.replace(dest)
        return dest
    finally:
        if tmp.exists():
            tmp.unlink()


def _add_tar_bytes(tf: tarfile.TarFile, arcname: str, data: bytes, mode: int = 0o644) -> None:
    info = tarfile.TarInfo(name=arcname)
    info.size = len(data)
    info.mode = mode
    info.mtime = 0
    tf.addfile(info, io.BytesIO(data))


def render_guest_provision_script(*, with_3d: bool = False) -> str:
    extra_install = ""
    extra_export = ""
    if with_3d:
        extra_install = (
            "apt-get install -y --no-install-recommends "
            "linux-image-arm64-16k mesa-vulkan-drivers libgl1-mesa-dri libegl-mesa0 vulkan-tools\n"
            'printf \'SUBSYSTEM=="drm", KERNEL=="renderD*|card*", MODE="0666"\\n\' '
            '> /etc/udev/rules.d/99-unclassic-drm.rules\n'
        )
        extra_export = (
            'VML16=$(ls -1 /boot/vmlinuz-*-16k | sort -V | tail -n1)\n'
            'INI16=$(ls -1 /boot/initrd.img-*-16k | sort -V | tail -n1)\n'
            'cp -L "$VML16" "$EXP/vmlinuz-16k"\n'
            'cp -L "$INI16" "$EXP/initrd-16k.img"\n'
        )
    return GUEST_PROVISION_SCRIPT.replace("{extra_3d_install}", extra_install).replace(
        "{extra_3d_export}", extra_export
    ).replace('{{"root_uuid":', '{"root_uuid":').replace(')"}}', ')"}')


def build_stage_tar(build_dir: Path, tar_path: Path, *, with_3d: bool = False) -> None:
    for name in REQUIRED_APPLIANCE_BINS:
        p = build_dir / name
        if not p.is_file():
            raise FileNotFoundError(
                f"Missing ARM64 guest binary {p}. Run applications/build.sh first."
            )
    with tarfile.open(tar_path, "w") as tf:
        for name in REQUIRED_APPLIANCE_BINS:
            tf.add(build_dir / name, arcname=f"bins/{name}")
        _add_tar_bytes(
            tf,
            "provision-guest.sh",
            render_guest_provision_script(with_3d=with_3d).encode(),
            mode=0o755,
        )
        _add_tar_bytes(
            tf,
            "manifest.json",
            (json.dumps(INITIAL_MANIFEST, indent=2) + "\n").encode(),
        )
        _add_tar_bytes(tf, "zram-generator.conf", ZRAM_GENERATOR_CONF.encode())
        _add_tar_bytes(tf, "20-dhcp.network", NETWORK_DHCP_CONF.encode())
        _add_tar_bytes(tf, "99-virtio-ports.rules", UDEV_VIRTIO_PORTS_RULES.encode())
        _add_tar_bytes(tf, "99-unclassic-pulse.conf", PIPEWIRE_PULSE_UNCLASSIC_CONF.encode())
        _add_tar_bytes(tf, "unclassic-audio-launch.sh", AUDIO_LAUNCH_SCRIPT.encode(), mode=0o755)
        _add_tar_bytes(tf, "unclassic-audio.service", SYSTEMD_UNCLASSIC_AUDIO.encode())
        _add_tar_bytes(tf, "unclassic-sessiond.service", SYSTEMD_UNCLASSIC_SESSIOND.encode())
        _add_tar_bytes(tf, "unclassic-pkgd.service", SYSTEMD_UNCLASSIC_PKGD.encode())
        here = Path(__file__).parent
        _add_tar_bytes(tf, "platinum.css", (here / "platinum.css").read_bytes())
        _add_tar_bytes(tf, "gtk-settings.ini", (here / "gtk-settings.ini").read_bytes())
        _add_tar_bytes(tf, "user.js", (here / "firefox-user.js").read_bytes())
        _add_tar_bytes(tf, "sheepstation-pdf.ppd", SHEEPSTATION_PDF_PPD.encode())


def _extract_boot_export(export_raw: Path, out_dir: Path) -> dict:
    allowed = {"vmlinuz", "initrd.img", "vmlinuz-16k", "initrd-16k.img", "metadata.json"}
    with tarfile.open(export_raw, "r:") as tf:
        for member in tf.getmembers():
            if member.isdir() and member.name in {".", "./"}:
                continue
            name = Path(member.name).name
            if name not in allowed:
                raise RuntimeError(f"Unexpected export member {member.name}")
            src = tf.extractfile(member)
            if src is None:
                continue
            target = out_dir / name
            with target.open("wb") as dst:
                shutil.copyfileobj(src, dst)
    return json.loads((out_dir / "metadata.json").read_text())


def _wait_serial_until(
    master_fd: int,
    needles: tuple[bytes, ...],
    timeout_s: float,
    log_f,
    proc: sp.Popen | None = None,
) -> tuple[bytes, bytes]:
    deadline = time.monotonic() + timeout_s
    buf = bytearray()
    while time.monotonic() < deadline:
        r, _, _ = select.select([master_fd], [], [], 0.5)
        if not r:
            if proc is not None and proc.poll() is not None:
                break
            continue
        try:
            chunk = os.read(master_fd, 4096)
        except OSError:
            break
        if not chunk:
            break
        buf.extend(chunk)
        if log_f is not None:
            log_f.write(chunk)
            log_f.flush()
        for needle in needles:
            if needle in buf:
                return needle, bytes(buf)
    raise TimeoutError(f"Timed out waiting on serial for {needles!r}; tail={bytes(buf[-1200:])!r}")


def _wait_proc_draining_serial(
    master_fd: int, proc: sp.Popen, log_f, timeout_s: float = 60.0
) -> int:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        r, _, _ = select.select([master_fd], [], [], 0.25)
        if r:
            try:
                chunk = os.read(master_fd, 4096)
            except OSError:
                chunk = b""
            if chunk and log_f is not None:
                log_f.write(chunk)
                log_f.flush()
        rc = proc.poll()
        if rc is not None:
            while True:
                r2, _, _ = select.select([master_fd], [], [], 0.05)
                if not r2:
                    break
                try:
                    tail = os.read(master_fd, 4096)
                except OSError:
                    break
                if not tail:
                    break
                if log_f is not None:
                    log_f.write(tail)
                    log_f.flush()
            return rc
    raise TimeoutError(f"QEMU did not exit within {timeout_s}s after poweroff")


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


def _wait_boot_login(master_fd: int, proc: sp.Popen, timeout_s: float, log_f) -> bytes:
    deadline = time.monotonic() + timeout_s
    buf = bytearray()
    prompted_at = 0
    login_sent = False
    while time.monotonic() < deadline:
        r, _, _ = select.select([master_fd], [], [], 0.5)
        if not r:
            if proc.poll() is not None:
                break
            continue
        try:
            chunk = os.read(master_fd, 4096)
        except OSError:
            break
        if not chunk:
            break
        buf.extend(chunk)
        if log_f is not None:
            log_f.write(chunk)
            log_f.flush()
        tail = bytes(buf[prompted_at:])
        for shell_marker in (b"root@debian", b"root@unclassic", b"root@localhost", b":~#"):
            if shell_marker in tail:
                return bytes(buf)
        if b"Press any key to proceed --" in tail:
            prompted_at = len(buf)
            os.write(master_fd, b"x")
            continue
        if b"new root password (empty to skip):" in tail or b"new root password again:" in tail:
            prompted_at = len(buf)
            os.write(master_fd, b"unclassic\r")
            continue
        if not login_sent and b"localhost login:" in tail:
            login_sent = True
            prompted_at = len(buf)
            os.write(master_fd, b"root\r")
            continue
        if login_sent and b"Password:" in tail:
            prompted_at = len(buf)
            os.write(master_fd, b"unclassic\r")
            continue
    raise TimeoutError(f"Timed out waiting for login shell; tail={bytes(buf[-1200:])!r}")


def provision_appliance(
    out_dir: Path,
    build_dir: Path,
    *,
    cache_dir: Path = DEFAULT_CACHE_DIR,
    disk_size: str = DEBIAN_DEFAULT_DISK_SIZE,
    ram_mb: int = 2048,
    cpus: int = 4,
    accel: str | None = None,
    timeout_s: float = 900.0,
    with_3d: bool = False,
) -> Path:
    out_dir.mkdir(parents=True, exist_ok=True)
    os.chmod(out_dir, 0o700)
    exclude_from_timemachine(out_dir)

    egress_bin = build_dir / "uc-egress"
    if not egress_bin.is_file():
        raise FileNotFoundError(f"Missing {egress_bin}. Run applications/build.sh first.")
    uefi_code = find_uefi_code()
    base_qcow = download_debian_image(cache_dir)

    disk_path = out_dir / "appliance.qcow2"
    shutil.copyfile(base_qcow, disk_path)
    sp.run(["qemu-img", "resize", str(disk_path), disk_size], check=True)

    payload_tar = out_dir / ".stage-payload.tar"
    export_raw = out_dir / ".boot-export.raw"
    log_path = out_dir / "provision.log"
    build_stage_tar(build_dir, payload_tar, with_3d=with_3d)
    with export_raw.open("wb") as f:
        f.truncate(128 * 1024 * 1024)

    eff_accel = accel or ("hvf" if sys.platform == "darwin" else "tcg")
    cpu_arg = "host" if eff_accel in {"hvf", "kvm"} else "max"

    try:
        with ExitStack() as stack:
            egress_sock, qemu_net_sock = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
            stack.enter_context(egress_sock)
            stack.enter_context(qemu_net_sock)
            egress_proc = stack.enter_context(
                sp.Popen(
                    [str(egress_bin), "--fd", str(egress_sock.fileno())],
                    pass_fds=(egress_sock.fileno(),),
                    stdin=sp.DEVNULL,
                    stdout=sp.DEVNULL,
                    stderr=sp.PIPE,
                    start_new_session=True,
                )
            )
            stack.callback(_cleanup_proc, egress_proc)
            egress_sock.close()

            master_fd, slave_fd = pty.openpty()
            stack.callback(os.close, master_fd)
            flags = fcntl.fcntl(master_fd, fcntl.F_GETFL)
            fcntl.fcntl(master_fd, fcntl.F_SETFL, flags | os.O_NONBLOCK)

            qemu_cmd = [
                "qemu-system-aarch64",
                "-machine", "virt",
                "-accel", eff_accel,
                "-cpu", cpu_arg,
                "-smp", str(cpus),
                "-m", str(ram_mb),
                "-bios", str(uefi_code),
                "-smbios", "type=11,value=io.systemd.credential:firstboot.timezone=UTC",
                "-smbios", "type=11,value=io.systemd.credential:firstboot.locale=C.UTF-8",
                "-smbios", "type=11,value=io.systemd.credential:firstboot.keymap=us",
                "-smbios", "type=11,value=io.systemd.credential:firstboot.hostname=unclassic",
                "-drive", f"file={disk_path},if=none,id=root0,format=qcow2,discard=unmap,detect-zeroes=unmap",
                "-device", "virtio-scsi-pci,id=scsi0",
                "-device", "scsi-hd,drive=root0,scsi-id=0,lun=0",
                "-drive", f"file={payload_tar},if=none,id=pay0,format=raw,readonly=on",
                "-device", "virtio-blk-pci,drive=pay0,serial=ucpayload",
                "-drive", f"file={export_raw},if=none,id=exp0,format=raw",
                "-device", "virtio-blk-pci,drive=exp0,serial=ucexport",
                "-netdev", f"stream,id=net0,addr.type=fd,addr.str={qemu_net_sock.fileno()}",
                "-device", "virtio-net-pci,netdev=net0",
                "-display", "none",
                "-serial", "stdio",
            ]
            log_f = stack.enter_context(log_path.open("wb"))
            qemu_proc = stack.enter_context(
                sp.Popen(
                    qemu_cmd,
                    stdin=slave_fd,
                    stdout=slave_fd,
                    stderr=slave_fd,
                    pass_fds=(qemu_net_sock.fileno(),),
                    start_new_session=True,
                )
            )
            stack.callback(_cleanup_proc, qemu_proc)
            os.close(slave_fd)
            qemu_net_sock.close()

            _wait_boot_login(master_fd, qemu_proc, timeout_s=180.0, log_f=log_f)

            cmd = (
                b"mkdir -p /tmp/uc-stage && "
                b"tar -xf /dev/disk/by-id/virtio-ucpayload -C /tmp/uc-stage && "
                b"(bash /tmp/uc-stage/provision-guest.sh || printf '__UC_PROVISION_%s__\\n' FAIL)\n"
            )
            os.write(master_fd, cmd)
            matched, _ = _wait_serial_until(
                master_fd,
                (b"__UC_PROVISION_OK__", b"__UC_PROVISION_FAIL__"),
                timeout_s=timeout_s,
                log_f=log_f,
                proc=qemu_proc,
            )
            if b"__UC_PROVISION_OK__" not in matched:
                raise RuntimeError(f"Guest provisioning failed; see {log_path}")

            rc = _wait_proc_draining_serial(master_fd, qemu_proc, log_f, timeout_s=60.0)
            if rc != 0:
                raise RuntimeError(f"QEMU provision exited with code {rc}; see {log_path}")

            egress_proc.terminate()
            try:
                egress_proc.wait(timeout=5)
            except sp.TimeoutExpired:
                egress_proc.kill()

        meta = _extract_boot_export(export_raw, out_dir)
        exclude_from_timemachine(out_dir)
        print(f"PROVISIONED {out_dir} distro={meta.get('distro')} root_uuid={meta.get('root_uuid')}")
        return disk_path
    finally:
        for tmp in (payload_tar, export_raw):
            if tmp.exists():
                tmp.unlink()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path, help="Output appliance directory")
    parser.add_argument("--build", required=True, type=Path, help="Build output dir with ARM64 binaries + uc-egress")
    parser.add_argument("--cache-dir", type=Path, default=DEFAULT_CACHE_DIR)
    parser.add_argument("--disk-size", default=DEBIAN_DEFAULT_DISK_SIZE)
    parser.add_argument("--ram-mb", type=int, default=2048)
    parser.add_argument("--cpus", type=int, default=4)
    parser.add_argument("--accel", default=None)
    parser.add_argument("--timeout", type=float, default=900.0)
    parser.add_argument("--with-3d", action="store_true", help="Install 16k kernel and Mesa Venus/Zink 3D stack")
    args = parser.parse_args()
    provision_appliance(
        args.out,
        args.build,
        cache_dir=args.cache_dir,
        disk_size=args.disk_size,
        ram_mb=args.ram_mb,
        cpus=args.cpus,
        accel=args.accel,
        timeout_s=args.timeout,
        with_3d=args.with_3d,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
