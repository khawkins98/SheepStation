"""One disposable Mac and one diskless Linux VM. Acquires a shared boot lease."""
import argparse
import hashlib
import io
import os
from pathlib import Path
import re
import select
import socket
import subprocess as sp
import sys
import tempfile
import signal
import time

# Resolve the local tools before loading the emulator adapters.
sys.path.insert(0, str(TOOLS := Path(__file__).resolve().parents[1]))
import apm
import ata_driver
from sheeplib import hfs
import wayland_bridge
from alpine.images import INITRD, KERNEL, LIVE


def gallery_window(data):
    """Suggest one Finder window on the newly generated classic HFS disk."""
    # Apple TN1150, finderInfo[2], documents the traditional open-window
    # chain. Classic HFS stores drFndrInfo at MDB + 92. Touch only its
    # third word in the fresh primary and alternate MDBs, never the boot
    # blessing. Missing or unfamiliar metadata leaves manual navigation.
    blocks = (hfs.MDB_OFFSET, len(data) - 2 * hfs.HFS_BLOCK_SIZE)
    if blocks[1] <= blocks[0] or any(
        data[b:b + 2] != b"BD" or data[b + 92:b + 116] != bytes(24)
        for b in blocks
    ):
        return data
    try:
        volume = hfs.HfsVolume(io.BytesIO(data), size=len(data))
        if volume.volname != "Gallery":
            return data
        _, folders = volume.catalog_records()
    except hfs.HfsError:
        return data
    ids = [f.dirid for f in folders if f.parent == 2 and f.name == "Linux Applications"]
    if len(ids) != 1 or not 16 <= ids[0] < volume.next_cnid:
        return data
    out = bytearray(data)
    for b in blocks:
        out[b + 100:b + 104] = ids[0].to_bytes(4, "big")
    return bytes(out)


def gallery(work, app, *, folder=False, show_apps=False):
    # hfsutils edits an ordinary flat file. Its global .hcwd must be private.
    env = dict(os.environ, HOME=str(work))
    raw = work / "exchange.hfs"
    with raw.open("xb") as f:
        f.truncate(16 << 20)
    sp.run(["hformat", "-l", "Gallery", raw], env=env, check=True)
    try:
        target = ":Linux Applications" if folder else ":"
        if folder:
            sp.run(["hmkdir", target], env=env, check=True)
        for item in app if isinstance(app, list) else [app]:
            sp.run(["hcopy", "-m", item, target], env=env, check=True)
        sp.run(["hls", "-l", target], env=env, check=True)
    finally:
        sp.run(["humount"], env=env, check=True)
    exchange = work / "gallery.dsk"
    data = b"LK" + raw.read_bytes()[2:]
    if folder and show_apps:
        data = gallery_window(data)
    exchange.write_bytes(apm.wrap_hfs_with_driver(
        data, ata_driver.driver_image(), writable=True, name="Gallery"))
    return exchange


def media(work, app, system, *, folder=False, workspace_disk=None, show_apps=False):
    exchange = gallery(work, app, folder=folder, show_apps=show_apps)
    if workspace_disk is not None:
        return workspace_disk, exchange
    clone = work / "mac.dsk"
    sp.run(["/bin/cp", "-c", system, clone], check=True)
    return clone, exchange


def linux_args(boot, work, terminal, live, wayland=None, browser=False):
    kernel, base = boot / "vmlinuz-virt", boot / "initramfs-virt"
    for path, digest in [(kernel, KERNEL), (base, INITRD)]:
        if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            raise ValueError(f"Unexpected Alpine image {path}")
    if terminal or wayland:
        initrd, init = base, "/bin/sh"
    else:
        initrd, init = work / "art.gz", "/unclassic"
        sp.run([TOOLS / "unclassic/linux/build.sh", base, initrd], check=True)
    options = "console=ttyAMA0 quiet rdinit=" + init
    devices = []
    if live:
        iso = live.resolve(strict=True)
        with iso.open("rb") as f:
            if hashlib.file_digest(f, "sha256").hexdigest() != LIVE:
                raise ValueError("Unexpected Alpine live media")
        options = "modules=loop,squashfs,sd-mod,usb-storage,virtio_blk console=ttyAMA0 quiet"
        # Keep host paths out of QEMU's comma-delimited option parser.
        disk = work / "live.iso"
        disk.symlink_to(iso)
        devices = ["-drive", f"file={disk},format=raw,if=none,id=live,readonly=on",
                   "-device", "virtio-blk-pci,drive=live"]
    if wayland:
        devices += wayland_bridge.disks(wayland, work, browser)
    return ["qemu-system-aarch64", "-name", "Unclassic", "-nodefaults",
            "-no-user-config", "-M", "virt", "-accel", "hvf", "-cpu", "host",
            "-smp", "2" if wayland else "1", "-m", "4096M" if browser else "2048M" if wayland else "512M", "-display", "none", "-monitor", "none",
            "-nic", "none", "-no-reboot", "-chardev", "stdio,id=tty,signal=off,mux=off",
            "-serial", "chardev:tty", "-kernel", kernel, "-initrd", initrd,
            "-append", options, *devices]


class Cancellation:
    """Defer signals across Popen so we never lose a newly created child."""
    signum = 0

    def request(self, signum, _):
        self.signum = signum


SCENE = re.compile(rb"UC [12] [0-9]{1,10} [01] [01] [a-zA-Z0-9 |:]{1,95} [0-9a-f]{8192}")


def relay(mac, linux, listener, terminal, cancel, wayland=None, browser=False):
    # No reconnect or replay. Kernel buffers backpressure both endpoints.
    while not cancel.signum and mac.poll() is None and linux.poll() is None:
        if select.select([listener], [], [], 0.25)[0]:
            break
    else:
        return
    peer, _ = listener.accept()
    Path(listener.getsockname()).unlink()
    listener.close()
    with peer:
        peer.setblocking(False)
        os.set_blocking(linux.stdin.fileno(), False)
        os.set_blocking(linux.stdout.fileno(), False)
        to_linux, to_mac, line = bytearray(), bytearray(), bytearray()
        commands = bytearray()
        frames = wayland_bridge.FrameStream() if wayland else None
        print("Unclassic attached", flush=True)
        while not cancel.signum and mac.poll() is None and linux.poll() is None:
            reads, writes = [], []
            if len(to_linux) < 4096:
                reads.append(peer)
            if len(to_mac) < 65536:
                reads.append(linux.stdout)
            if to_linux:
                writes.append(linux.stdin)
            if to_mac:
                writes.append(peer)
            ready, writable, _ = select.select(reads, writes, [], 0.25)
            for stream in ready:
                chunk = os.read(stream.fileno(), 4096)
                if not chunk:
                    return
                if stream is peer and wayland:
                    commands.extend(chunk)
                    while b"\n" in commands:
                        request, _, commands = commands.partition(b"\n")
                        if not wayland_bridge.allowed(request, browser):
                            print("Invalid Wayland command. Disconnecting.", file=sys.stderr)
                            return
                        to_linux.extend(request + b"\n")
                    if len(commands) > 40:
                        print("Oversized Wayland command. Disconnecting.", file=sys.stderr)
                        return
                elif stream is peer:
                    to_linux.extend(chunk)
                elif terminal:
                    to_mac.extend(chunk)
                else:
                    # Discard serial boot noise. Only complete Linux frame records
                    # can reach the graphics client. Never parse shell output here.
                    line.extend(chunk)
                    while b"\n" in line:
                        record, _, line = line.partition(b"\n")
                        if frames:
                            pixels = frames.apply(record)
                            if pixels is None:
                                if record.startswith((b"UW ", b"UD ")):
                                    print("Invalid Wayland frame. Disconnecting.", file=sys.stderr)
                                    return
                                continue
                        elif SCENE.fullmatch(record):
                            pixels = bytes.fromhex(record[-8192:].decode())
                        else:
                            continue
                        header = record[:record.rfind(b" ")].decode()
                        digest = hashlib.sha256(pixels).hexdigest()
                        print("Linux frame", header, digest[:16], len(record)+1, flush=True)
                        to_mac.extend(record + b"\n")
                    if len(line) > 50000:
                        return
            for stream in writable:
                buf = to_mac if stream is peer else to_linux
                del buf[:os.write(stream.fileno(), buf)]


def stop_linux(linux):
    if linux.poll() is None:
        linux.terminate()
        try:
            linux.wait(4)
        except sp.TimeoutExpired:
            linux.kill()
            linux.wait()


def drain_mac(mac):
    # The nested admission relay may exit before ss-slot-boot has finished
    # forwarding TERM. This process group belongs to our new session alone.
    # Do not release the media or boot lease while a descendant is alive.
    if mac.poll() is None:
        try:
            os.killpg(mac.pid, signal.SIGTERM)
        except ProcessLookupError:
            pass
    mac.wait()
    next_notice = time.monotonic() + 10
    while True:
        try:
            os.killpg(mac.pid, 0)
        except ProcessLookupError:
            return
        if time.monotonic() >= next_notice:
            try:
                print(f"Waiting for Mac session {mac.pid} to drain", file=sys.stderr)
            except (OSError, ValueError):
                # The CLI output pipe can disappear before the Mac exits.
                pass
            next_notice += 30
        time.sleep(0.1)


def supervise(cmd, args, listener, work, cancel):
    linux_cmd = linux_args(args.boot, work, args.terminal, args.live, args.wayland, args.browser)
    if cancel.signum:
        return 128 + cancel.signum
    with sp.Popen(linux_cmd, stdin=sp.PIPE, stdout=sp.PIPE, bufsize=0,
                  start_new_session=True) as linux:
        mac = None
        try:
            if args.wayland:
                wayland_bridge.bootstrap(linux, cancel, args.browser)
            if cancel.signum:
                return 128 + cancel.signum
            print(f"Linux PID {linux.pid}. Open Gallery, then {args.app.stem}.", flush=True)
            mac = sp.Popen(cmd, start_new_session=True)
            try:
                relay(mac, linux, listener, args.terminal, cancel, args.wayland, args.browser)
            except (BrokenPipeError, ConnectionResetError):
                pass
            failed = linux.poll() is not None and not cancel.signum
            if failed:
                print("Linux exited unexpectedly. Shut down the Mac to finish.", file=sys.stderr)
            stop_linux(linux)
            print("Unclassic detached", flush=True)
            while mac.poll() is None and not cancel.signum:
                try:
                    mac.wait(timeout=0.25)
                except sp.TimeoutExpired:
                    continue
            if cancel.signum:
                return 128 + cancel.signum
            return mac.returncode or int(failed)
        finally:
            stop_linux(linux)
            if mac is not None:
                drain_mac(mac)


def application_command(args, work, clone, exchange):
    cmd = [
        TOOLS / "sheep",
        "boot",
        "--profile",
        "newworld-native-product-v0228",
        "--system",
        clone,
        "--exchange",
        exchange,
        "--label",
        "unclassic",
        "--timeout",
        str(args.timeout),
        "--env",
        "NS_UNCLASSIC_PAIR=" + str(work),
    ]
    # The optional UI observer can record window titles and raw guest data.
    # The Settings controller clears inherited overrides. Keep diagnostics
    # on the explicit VNC test path only.
    if args.vnc:
        cmd += ["--env", "NS_UI_AUTH=1"]
    else:
        cmd += ["--gui"]
    cmd += ["--", "--test-boot"]
    return cmd


def admission(*, gui=False):
    cancel = Cancellation()
    for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
        signal.signal(sig, cancel.request)
    lease_mode = None
    if os.environ.get("NS_BOOT_ADMITTED") not in ("shared", "exclusive"):
        lease_mode = "shared"
    elif gui and os.environ.get("NS_GUI_ADMITTED") != "exclusive":
        lease_mode = "gui"
    if lease_mode:
        # The lease forwards TERM but a terminal interrupt could release it
        # while its child still drains. Only this foreground proxy gets Ctrl-C.
        lease = [TOOLS / "ns-host-lease", lease_mode, "--purpose", "Unclassic demo", "--",
                 sys.executable, Path(sys.argv[0]).resolve(), *sys.argv[1:]]
        with sp.Popen(lease, start_new_session=True) as owner:
            while not cancel.signum:
                try:
                    sys.exit(owner.wait(timeout=0.25))
                except sp.TimeoutExpired:
                    continue
            # A signal forwarded between lease acquisition and child spawn
            # can be lost. Retry until the lease owner confirms teardown.
            while owner.poll() is None:
                owner.terminate()
                try:
                    owner.wait(timeout=3)
                except sp.TimeoutExpired:
                    continue
            sys.exit(128 + cancel.signum)
    return cancel


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--system", type=Path, required=True)
    parser.add_argument("--boot", type=Path, required=True)
    parser.add_argument("--mac-build", type=Path, required=True)
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--terminal", action="store_true")
    modes.add_argument("--wayland", type=Path, help="calculator directory with repo.tar and helper.tar")
    modes.add_argument("--browser", type=Path, help="offline Firefox directory with repo, helper and site tar files")
    parser.add_argument("--live", type=Path, help="read-only Alpine virt 3.25.0 aarch64 ISO")
    parser.add_argument("--vnc", action="store_true")
    parser.add_argument("--timeout", type=int, default=900)
    args = parser.parse_args()
    if args.browser:
        args.wayland = args.browser
    if args.live and not (args.terminal or args.wayland):
        parser.error("--live requires --terminal, --browser or --wayland")
    if args.wayland and not args.live:
        parser.error("Wayland modes require --live")
    cancel = admission(gui=not args.vnc)
    name = "Unclassic"
    if args.terminal:
        name += "TTY"
    elif args.wayland:
        name += "Web" if args.browser else "Calc"
    args.app = args.mac_build / (name + ".bin")
    os.umask(0o077)
    with tempfile.TemporaryDirectory(prefix="unc-", dir="/tmp") as tmp, socket.socket(
            socket.AF_UNIX, socket.SOCK_STREAM) as listener:
        work = Path(tmp)
        clone, exchange = media(work, args.app, args.system)
        path = str(work / "bridge")
        listener.bind(path)
        listener.listen(1)
        cmd = [TOOLS / "sheep", "boot", "--profile", "newworld-native-product-v0228",
               "--system", clone, "--exchange", exchange, "--label", "unclassic",
               "--timeout", str(args.timeout), "--env", "NS_UI_AUTH=1",
               "--env", "NS_UNCLASSIC_SOCKET=" + path]
        if not args.vnc:
            cmd.append("--gui")
        cmd += ["--", "--test-boot"]
        return supervise(cmd, args, listener, work, cancel)


if __name__ == "__main__":
    sys.exit(main())
