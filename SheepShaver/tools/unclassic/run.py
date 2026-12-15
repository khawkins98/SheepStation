"""One disposable Mac and one diskless Linux VM. Acquires a shared boot lease."""
import hashlib
import io
import os
from pathlib import Path
import subprocess as sp
import sys
import signal
import time

# Resolve the local tools before loading the emulator adapters.
sys.path.insert(0, str(TOOLS := Path(__file__).resolve().parents[1]))
import apm
import ata_driver
from sheeplib import hfs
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


def linux_args(boot, work, terminal, live, wayland=None, browser=False, *, net_fd=None):
    kernel, base = boot / "vmlinuz-virt", boot / "initramfs-virt"
    for path, digest in [(kernel, KERNEL), (base, INITRD)]:
        if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            raise ValueError(f"Unexpected Alpine image {path}")
    if terminal or wayland:
        initrd, init = base, "/bin/sh"
    else:
        raise ValueError("legacy drawing demo retired in Milestone 1")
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
        for name in ("repo", "helper", "site") if browser else ("repo", "helper"):
            path = (Path(wayland) / (name + ".tar")).resolve(strict=True)
            if not path.is_file() or path.stat().st_size % 512:
                raise ValueError(f"Expected block-aligned tar file {path}")
            tar_disk = work / (name + ".tar")
            tar_disk.symlink_to(path)
            devices += ["-drive", f"file={tar_disk},format=raw,if=none,id={name},readonly=on",
                        "-device", f"virtio-blk-pci,drive={name}"]
    if net_fd is None:
        net_args = ["-nic", "none"]
    else:
        net_args = [
            "-netdev", f"stream,id=net0,addr.type=fd,addr.str={int(net_fd)}",
            "-device", "virtio-net-pci,netdev=net0,mac=5a:94:ef:e4:0c:ee",
        ]
    return ["qemu-system-aarch64", "-name", "Unclassic", "-nodefaults",
            "-no-user-config", "-M", "virt", "-accel", "hvf", "-cpu", "host",
            "-smp", "2" if wayland else "1", "-m", "4096M" if browser else "2048M" if wayland else "512M", "-display", "none", "-monitor", "none",
            *net_args, "-no-reboot", "-chardev", "stdio,id=tty,signal=off,mux=off",
            "-serial", "chardev:tty", "-kernel", kernel, "-initrd", initrd,
            "-append", options, *devices]


class Cancellation:
    """Defer signals across Popen so we never lose a newly created child."""
    signum = 0

    def request(self, signum, _):
        self.signum = signum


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
