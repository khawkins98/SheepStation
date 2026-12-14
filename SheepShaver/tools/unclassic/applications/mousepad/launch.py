"""One disposable application session on an isolated Mac Gallery and offline Linux VM."""

import argparse
from contextlib import ExitStack
import io
import os
from pathlib import Path
import re
import select
import socket
import string
import subprocess as sp
import sys
import tarfile
import tempfile
import threading
import time
import zlib

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import shared
import volumes
from shared import run, wayland_bridge
from mousepad.profiles import EXPERIMENTS, MANIFEST, PROFILES, executable

# Never enable these actions for a browser or forward arbitrary keysyms.
KEYS = frozenset(
    b"space backspace enter escape tab period minus up down left right "
    b"pageup pagedown home new window open save saveas close quit undo all "
    b"cut copy paste find".split()
)


def allowed(line, browser):
    if browser:
        return False
    if line.startswith(b"UW KEY ") and line.endswith(b" 0"):
        key = bytes(line[7:-2])
        return key in KEYS or re.fullmatch(rb"[A-Za-z0-9]", key) is not None
    return line == b"UW GET 0 0" or (
        line.startswith(b"UW CLICK ") and wayland_bridge.allowed(line, False)
    )


# Keep the named period and minus tokens in both modes. All other
# printable ASCII symbols are single-byte keys in library mode only.
SYMBOL_COMMANDS = frozenset(
    f"UW KEY {key} 0".encode("ascii") for key in string.punctuation if key not in ".-"
)


def library_allowed(line, browser):
    return not browser and (allowed(line, False) or bytes(line) in SYMBOL_COMMANDS)


class Views:
    """Require one bounded, title-free Sway observation per revision."""

    def __init__(self, pid):
        self.pid = pid
        self.pending = False

    def __call__(self, record, revision):
        if record.startswith(b"UR "):
            if not self.pending:
                raise ValueError("frame without view metadata")
            self.pending = False
            return False
        if (
            self.pending
            or len(record) > 64
            or not re.fullmatch(
                rb"UT [1-9][0-9]{0,9} [1-9][0-9]{0,9} [1-9][0-9]{0,19} [0-9]{1,3} [0-9]{1,3}",
                record,
            )
        ):
            raise ValueError("unexpected view record")
        seq, pid, node, tiled, floating = map(int, record.split()[1:])
        if seq != revision or pid != self.pid or not 1 <= tiled + floating <= 128:
            raise ValueError("view does not match selected process")
        print("UT", seq, pid, node, tiled, floating, flush=True)
        self.pending = True
        return True


def shortcut(work, template, repo, digest, app):
    from icons import macbinary
    from mousepad.desktop import artwork

    label = EXPERIMENTS[app].label if app in EXPERIMENTS else PROFILES[app]
    data = template.read_bytes()
    if data[69:73] != b"UcLb":
        raise ValueError("unexpected library template")
    if app in EXPERIMENTS:
        from icons.experiment import artwork as builtin
        images = builtin(app)
    else:
        images = artwork(repo, digest, app)
    target = work / (label + ".bin")
    with target.open("xb") as out:
        out.write(macbinary(data, label, images))
    return target


def layer_disk(app, prepared):
    from prepared.cache import layer_size

    path, pin = prepared
    # The guest unpacks these bytes as root. No guest IPC can select
    # this path or vouch for a hash. Only host-built receipts qualify.
    if (
        app not in PROFILES
        or path.name != f"{app}-{pin}.raw"
        or path.is_symlink()
        or not path.is_file()
        or path.stat().st_size != layer_size(app)
        or shared.digest(path) != pin
    ):
        raise ValueError("unapproved prepared installation")
    return path.resolve(strict=True)


def prepare(args, work):
    app = getattr(args, "app", None)
    if app in EXPERIMENTS:
        if any(getattr(args, key, None) is not None
               for key in ("prepared", "volume_build", "workspace_disk")):
            raise ValueError("isolated trials cannot use layers or sharing")
    elif app is not None:
        executable(app)  # Reject unapproved callers of the Python entry point.
    volume = getattr(args, "volume_build", None)
    if volume is not None and not app:
        raise ValueError("volume sharing requires an approved library app")
    helper = "library-helper" if app else "helper"
    template = "build/Library.bin" if app else "build/Mousepad.bin"
    pins = shared.build_pins(args.build)
    for name in (helper, template):
        if shared.digest(args.build / name) != pins.get(name):
            raise ValueError("unapproved build input: " + name)
    repo = Path(args.repo[0]).resolve(strict=True)
    if shared.digest(repo) != args.repo[1]:
        raise ValueError("unapproved Alpine repository")
    assets = work / "assets"
    assets.mkdir()
    prepared = getattr(args, "prepared", None)
    disk = layer_disk(app, prepared) if prepared else repo
    (assets / "repo.tar").symlink_to(disk)
    extra = [shared.PLATINUM] if app else []
    if volume is not None:
        from icons.terminal import volume_shortcut

        # A separate, host-approved build supplies both halves of sharing.
        # Nothing in the application package can opt a trial into D.
        pins = shared.build_pins(volume)
        if shared.digest(volume / "volume") != pins.get("volume"):
            raise ValueError("unapproved volume helper")
        template_name = "build/VolumeShare.bin"
        share = volume_shortcut(work, volume / template_name, pins.get(template_name))
        extra.append(("volume", volume / "volume"))
    if prepared:
        extra.append(("restore.sh", HERE.parent / "prepared/restore.sh"))
        print("Verified read-only installation", app, flush=True)
    with tarfile.open(assets / "helper.tar", "x", format=tarfile.USTAR_FORMAT) as tar:
        for name, path in [
            ("helper", args.build / helper),
            ("start.sh", HERE / "start.sh"),
            ("sway.conf", HERE / "sway.conf"),
        ] + extra:
            with path.open("rb") as src:
                entry = tarfile.TarInfo(name)
                entry.size = os.fstat(src.fileno()).st_size
                entry.mode = 0o755 if name in ("helper", "volume") else 0o644
                tar.addfile(entry, src)
        if prepared:
            from prepared.cache import add_profile

            add_profile(tar, app)
        if app:
            # Linux consumes a single host-generated record. Keep the
            # worker's profile ID distinct from the privileged install inputs.
            profile = EXPERIMENTS[app] if app in EXPERIMENTS else MANIFEST[app]
            fields = (app, profile.executable, *profile.dependencies)
            for name, value in (
                ("profile", app),
                ("install-profile", " ".join(fields) + "\n"),
            ):
                data = value.encode("ascii")
                entry = tarfile.TarInfo(name)
                entry.size = len(data)
                entry.mode = 0o444
                tar.addfile(entry, io.BytesIO(data))
    if app:
        items = [shortcut(work, args.build / template, repo, args.repo[1], app)]
        if volume is not None:
            items.append(share)
        return shared.session_media(work, items, args, folder=True)
    return run.media(work, args.build / template, args.system)


def identity(hello, app):
    # The helper has checked /proc/<pid>/exe against its own compiled
    # manifest. Require that same executable here before starting the Mac.
    if app is None:
        marker, path = b"MOUSEPAD", b"/usr/bin/mousepad"
    elif app in EXPERIMENTS:
        marker, path = b"LIBRARY", EXPERIMENTS[app].executable.encode("ascii")
    else:
        marker, path = b"LIBRARY", executable(app).encode("ascii")
    match = re.fullmatch(marker + rb" ([1-9][0-9]{0,9}) " + re.escape(path), hello)
    if not match:
        raise ValueError("unexpected application")
    return int(match[1])


class Companion:
    def __init__(self, linux):
        self.linux = linux

    def poll(self):
        # After bootstrap, helper exit is the only further serial activity.
        # A virtio port can stay open on the host after guest process death.
        if select.select([self.linux.stdout], [], [], 0)[0]:
            return 1
        return self.linux.poll()


def serve(work, args, cancel):
    clone, exchange = prepare(args, work)
    command = run.linux_args(args.boot, work, False, args.live, work / "assets")
    command[command.index("-m") + 1] = "4096M"
    with ExitStack() as stack:
        listener = stack.enter_context(socket.socket(socket.AF_UNIX))
        listener.bind(str(work / "W"))
        listener.listen(1)
        sharing = getattr(args, "volume_build", None) is not None
        command += ["-device", "virtio-serial-device,id=ucport"]
        ports, ends = {}, []
        for index, name in enumerate(("frames", "D") if sharing else ("frames",), 1):
            port, end = socket.socketpair()
            ports[name] = stack.enter_context(port)
            ends.append(stack.enter_context(end))
            command += [
                "-chardev",
                f"socket,id={name},fd={end.fileno()}",
                "-device",
                f"virtserialport,bus=ucport.0,nr={index},chardev={name},name=uc.{name}",
            ]
        linux = stack.enter_context(
            sp.Popen(
                command,
                pass_fds=tuple(end.fileno() for end in ends),
                stdin=sp.PIPE,
                stdout=sp.PIPE,
                bufsize=0,
                start_new_session=True,
            )
        )
        stack.callback(run.stop_linux, linux)
        for end in ends:
            end.close()
        print("COMPANION", linux.pid, flush=True)
        if getattr(args, "prepared", None):
            shared.bootstrap(linux, cancel, prepared=args.app)
        else:
            shared.bootstrap(linux, cancel)
        companion = Companion(linux)

        def stopped():
            return cancel.signum or companion.poll() is not None

        try:
            hello = shared.line_from(ports["frames"], 30, stopped)
            views = Views(identity(hello, getattr(args, "app", None)))
            if sharing:
                # The root bootstrap enforces separate users. Check the
                # dedicated service before offering either socket to the Mac.
                greeting = shared.line_from(ports["D"], 10, stopped)
                service = re.fullmatch(
                    rb"HELLO D [1-9][0-9]{0,4} ([1-9][0-9]{0,9}) [a-f0-9-]{36}",
                    greeting,
                )
                if not service or int(service[1]) == views.pid:
                    raise ValueError("unexpected volume service")
                volume = stack.enter_context(socket.socket(socket.AF_UNIX))
                volume.bind(str(work / "D"))
                volume.listen(1)
        except InterruptedError:
            if cancel.signum:
                return 128 + cancel.signum
            raise RuntimeError("application startup failed") from None
        print("MAPPED", hello.decode(), flush=True)
        cmd = run.application_command(args, work, clone, exchange)
        if cancel.signum:
            return 128 + cancel.signum
        mac = stack.enter_context(shared.mac_session(args, cmd))
        if sharing:
            stop = threading.Event()
            worker = threading.Thread(
                target=volumes.relay, args=(volume, ports["D"], stop)
            )
            worker.start()
        try:
            while not stopped() and mac.poll() is None:
                if select.select([listener], [], [], 0.2)[0]:
                    peer, _ = listener.accept()
                    # One image, one connection. Close the backlog before
                    # accepting any input. A restart needs a new launcher.
                    listener.close()
                    with peer:
                        shared.relay(
                            mac,
                            companion,
                            ports["frames"],
                            peer,
                            cancel,
                            False,
                            "W",
                            1,
                            allowed=library_allowed
                            if getattr(args, "app", None)
                            else allowed,
                            telemetry=views,
                        )
                    break
        except (ValueError, OSError, zlib.error) as exc:
            print("Application disconnected", type(exc).__name__, flush=True)
        finally:
            listener.close()
            # D must retire with the isolated VM, even if Finder stays open
            # after an editor crash or the user never opened Volume Sharing.
            if sharing:
                stop.set()
                worker.join()
                volume.close()
            run.stop_linux(linux)
        # Preserve native Mac work if the Linux helper exits or disconnects.
        while mac.poll() is None and not cancel.signum:
            time.sleep(0.2)
        return 128 + cancel.signum if cancel.signum else mac.returncode


def main():
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ["system", "boot", "live", "build"]:
        parser.add_argument("--" + name, required=True, type=Path)
    parser.add_argument("--repo", required=True, nargs=2, metavar=("TAR", "SHA256"))
    parser.add_argument(
        "--app",
        choices=(*PROFILES, *EXPERIMENTS),
        help="use a --library build and one approved application",
    )
    parser.add_argument("--vnc", action="store_true")
    parser.add_argument("--timeout", type=int, default=900)
    args = parser.parse_args()
    cancel = run.admission(gui=not args.vnc)
    print(
        "Use sample text only. All files disappear when the Linux session ends.",
        flush=True,
    )
    with tempfile.TemporaryDirectory(dir="/tmp", prefix="uc-editor-") as tmp:
        return serve(Path(tmp), args, cancel)


if __name__ == "__main__":
    sys.exit(main())
