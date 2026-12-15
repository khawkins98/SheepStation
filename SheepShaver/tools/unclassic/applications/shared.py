"""Run a fixed set of application channels on one disposable offline Alpine guest."""

import argparse
import errno
import fcntl
import hashlib
import os
import re
import select
import signal
import socket
import stat
import subprocess as sp
import sys
import tarfile
import tempfile
import threading
import time
from contextlib import ExitStack, contextmanager
from pathlib import Path

import sys
sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from alpine import stage as alpine_stage  # noqa: E402
import app_prefs
import catalog
import documents
import console
import notebook
import rfb_relay
import volumes
from mousepad.profiles import MUX_MANIFEST, render_mux_manifest
from records import record as print
from tracking import MenuClock

HERE = Path(__file__).resolve().parent
# Stage the same trusted GTK rules with either bootstrap. Keep them out of
# the approved package archive and the reusable installation layer.
PLATINUM = ("platinum.css", HERE / "platinum.css")
sys.path.insert(0, str(HERE.parent))
import run


def session_media(work, apps, args, *, folder):
    disk = getattr(args, "workspace_disk", None)
    if disk is None:
        return run.media(work, apps, args.system, folder=folder)
    if args.action != "workspace":
        raise ValueError("persistent disk outside workspace")
    return run.media(
        work, apps, args.system, folder=folder, workspace_disk=disk,
        show_apps=bool(getattr(args, "editors", None)),
    )


def bootstrap(linux, cancel, *, prepared=None):
    # The login and command are fixed host inputs to the pinned, RAM-only
    # Alpine live system. No Mac is running until the shell has been replaced.
    # Catch swapped media before starting a Mac with the wrong client.
    ready, other = b"\nUC SHARED READY\n", b"\nUW READY"
    steps = [
        (b"localhost login: ", b"root\r", 30),
        (
            b"localhost:~# ",
            b"cd /tmp && tar xf /dev/vdc && exec sh /tmp/start.sh\r",
            10,
        ),
        (ready, b"", 90),
    ]
    for token, reply, timeout in steps:
        pending = bytearray()
        deadline = time.monotonic() + timeout
        while token not in pending:
            if cancel.signum:
                return
            if time.monotonic() >= deadline:
                raise TimeoutError("Linux startup timed out")
            if not select.select([linux.stdout], [], [], 0.25)[0]:
                continue
            data = os.read(linux.stdout.fileno(), 4096)
            if not data:
                raise RuntimeError("Linux stopped during Wayland startup")
            pending.extend(data)
            if b"NO FRAME PORT" in pending:
                raise RuntimeError("no virtio port")
            if token == ready and b"localhost login: " in pending:
                raise RuntimeError("Linux startup failed")
            if token == ready and other in pending:
                raise RuntimeError(
                    "Wayland helper does not match the selected application"
                )
            del pending[:-8192]
        if token == ready and not pending.endswith(ready):
            raise RuntimeError("unexpected serial output after ready")
        if reply:
            linux.stdin.write(reply)
    if prepared:
        if (
            pending.replace(b"\r", b"")
            .splitlines()
            .count(b"UC RESTORED " + prepared.encode("ascii"))
            != 1
        ):
            raise RuntimeError("missing installed filesystem confirmation")
        print("Restored installation", prepared, flush=True)
    print("Shared Alpine ready", flush=True)


menu = MenuClock()


def line_from(port, timeout=10, dead=lambda: False):
    deadline = time.monotonic() + timeout
    out = bytearray()
    while len(out) < 128 and time.monotonic() < deadline:
        if dead():
            raise InterruptedError("closed during startup")
        if not select.select([port], [], [], 0.2)[0]:
            continue
        chunk = port.recv(1)
        if not chunk:
            raise EOFError("port closed")
        if chunk == b"\n":
            return bytes(out)
        out += chunk
    raise TimeoutError("port handshake")


def same_boot(ids, count=3):
    return (
        len(ids) == count
        and len({x[2] for x in ids}) == 1
        and all(len({x[i] for x in ids}) == count for i in [0, 1])
    )


@contextmanager
def mac_session(args, cmd):
    # Both the shared desktop and an isolated trial may use the working
    # disk. Require the workspace guard before starting either writer.
    guard = getattr(args, "workspace_guard", None)
    if getattr(args, "workspace_disk", None) is not None and guard is None:
        raise ValueError("unguarded workspace disk")
    # Popen can fail in the parent after creating a child. Without a
    # handle we cannot drain it. Only an exec refusal naming our launcher
    # proves that no writer started.
    if guard is not None:
        guard.mac_active = True
    try:
        mac = sp.Popen(cmd, start_new_session=True)
    except (FileNotFoundError, PermissionError) as exc:
        if (
            guard is not None
            and exc.filename is not None
            and cmd
            and (os.fsdecode(exc.filename) == os.fsdecode(cmd[0]))
        ):
            guard.mac_active = False
        raise
    try:
        yield mac
    finally:
        # The launcher may exit before its emulator. Only a successful
        # process-group drain permits another writer to use the disk.
        run.drain_mac(mac)
        if guard is not None:
            guard.mac_active = False


def shared(work, cmd, listeners, cancel, args, rec, *, owner=None, app_ids=None, socket_dir=None):
    online = bool(getattr(args, "online", False))
    uc3_entry = listeners.get("uc3")
    if uc3_entry is None:
        uc3_listeners = []
    elif isinstance(uc3_entry, (list, tuple)):
        uc3_listeners = list(uc3_entry)
    else:
        uc3_listeners = [uc3_entry]
    use_mux = bool(uc3_listeners or getattr(args, "mux", False))
    port_specs = [("mux", "uc.mux")] if use_mux else []
    legacy_slots = [k for k in listeners if k != "uc3"]
    for slot in legacy_slots:
        port_specs.append((slot, f"uc.{slot}"))
    effective_socket_dir = Path(socket_dir) if socket_dir is not None else work

    with ExitStack() as stack:
        egress_proc = None
        net_fd = None
        if online:
            egress_bin = Path(args.build) / "uc-egress"
            if not egress_bin.is_file():
                raise SystemExit("Missing uc-egress. Rebuild with applications/build.sh")
            egress_sock, qemu_net_sock = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
            stack.enter_context(egress_sock)
            stack.enter_context(qemu_net_sock)
            egress_cmd = [str(egress_bin), "--fd", str(egress_sock.fileno())]
            if os.environ.get("UC_EGRESS_VERBOSE") == "1" or os.environ.get("UC3_TRACE") == "1":
                egress_cmd.append("--verbose")
            egress_proc = stack.enter_context(
                sp.Popen(
                    egress_cmd,
                    pass_fds=(egress_sock.fileno(),),
                    stdin=sp.DEVNULL,
                    start_new_session=True,
                )
            )
            stack.callback(run.stop_linux, egress_proc)
            egress_sock.close()
            net_fd = qemu_net_sock.fileno()

        if online:
            launch = run.linux_args(args.boot, work, False, args.live, work / "assets", True, net_fd=net_fd)
        else:
            launch = run.linux_args(args.boot, work, False, args.live, work / "assets", True)
        if "libreoffice-writer" in (app_ids or ()):
            launch[launch.index("-m") + 1] = "6144M"
        launch += ["-device", "virtio-serial-device,id=ucport"]

        ports = {}
        ends = []
        for i, (key, port_name) in enumerate(port_specs, 1):
            port, end = socket.socketpair()
            ports[key] = stack.enter_context(port)
            ends.append(stack.enter_context(end))
            launch += [
                "-chardev",
                f"socket,id=app{key},fd={end.fileno()}",
                "-device",
                f"virtserialport,bus=ucport.0,nr={i},chardev=app{key},name={port_name}",
            ]
        pass_fds = tuple(s.fileno() for s in ends) + ((net_fd,) if net_fd is not None else ())
        linux = stack.enter_context(
            sp.Popen(
                launch,
                pass_fds=pass_fds,
                stdin=sp.PIPE,
                stdout=sp.PIPE,
                bufsize=0,
                start_new_session=True,
            )
        )
        stack.callback(run.stop_linux, linux)
        for end in ends:
            end.close()
        if online:
            qemu_net_sock.close()
        print("COMPANION", linux.pid, flush=True)
        bootstrap(linux, cancel)
        if cancel.signum:
            return 130
        mux_relay = None
        if use_mux:
            subset_manifest = (
                {k: MUX_MANIFEST[k] for k in app_ids}
                if app_ids is not None
                else MUX_MANIFEST
            )
            mux_relay = rfb_relay.MuxRelay(
                ports["mux"],
                uc3_listeners,
                manifest=subset_manifest,
                menu=menu,
                cancel=cancel,
            )
            mux_relay.wait_hello(timeout=10)
        ids = []
        for slot in legacy_slots:
            hello = line_from(ports[slot], dead=lambda: bool(cancel.signum))
            match = re.fullmatch(
                rb"HELLO "
                + slot.encode()
                + rb" ([1-9][0-9]*) ([1-9][0-9]*) ([a-f0-9-]{36})",
                hello,
            )
            if not match:
                raise ValueError("bad companion identity")
            ids.append(match.groups())
            print(hello.decode(), flush=True)
        if legacy_slots and not same_boot(ids, len(legacy_slots)):
            raise RuntimeError("expected separate users and managers on one boot")
        if mux_relay and ids and mux_relay.hello_info[2] != ids[0][2].decode("ascii"):
            raise RuntimeError("uc.mux boot_id does not match legacy slots")
        if cancel.signum:
            return 130
        if "N" in listeners:
            notes = notebook.Session(ports["N"], rec, args.state / "archive", menu)
        # Software Center handles next-boot preferences and optional trial
        # requests on the host. Keep it outside the Linux port and HELLO loop.
        center = getattr(args, "center", None)
        if center:
            service = _bind_unix_socket(stack, effective_socket_dir, "S", backlog=2)
        stop = threading.Event()
        # In library Macs the GUI owns the actual disk and emulator. Only
        # its pipe lifetime is exposed here. Never spawn or signal that Mac.
        mac = owner if owner is not None else stack.enter_context(mac_session(args, cmd))
        if mux_relay is not None:
            mux_relay.mac = mac
            mux_relay.linux = linux
        threads = []
        mux_thread = None

        def disconnect():
            stop.set()
            for worker in threads:
                worker.join()
            for k, listener in listeners.items():
                if k == "uc3":
                    for s in uc3_listeners:
                        s.close()
                else:
                    listener.close()

        try:
            if mux_relay is not None:
                mux_thread = threading.Thread(target=mux_relay.serve, args=(stop,))
                mux_thread.start()
                threads.append(mux_thread)
            if center:
                t = threading.Thread(target=center.serve, args=(service, stop, menu))
                t.start()
                threads.append(t)
            if "N" in listeners:
                t = threading.Thread(target=notes.relay, args=(listeners["N"], stop))
                t.start()
                threads.append(t)
            if "T" in listeners:
                t = threading.Thread(
                    target=console.managed
                    if getattr(args, "editors", None)
                    else console.relay,
                    args=(listeners["T"], ports["T"], stop, menu),
                )
                t.start()
                threads.append(t)
            if "D" in listeners:
                t = threading.Thread(
                    target=volumes.relay, args=(listeners["D"], ports["D"], stop)
                )
                t.start()
                threads.append(t)
            for slot in set(legacy_slots) - {"N", "T", "D"}:
                listeners[slot].close()
                raise RuntimeError(f"retired legacy graphics slot {slot!r}; use uc-mux")
            if owner is not None:
                owner.ready(work)
            while mac.poll() is None and not cancel.signum:
                relay_failed = mux_relay is not None and (
                    mux_relay.fatal_error is not None
                    or (mux_thread is not None and not mux_thread.is_alive())
                )
                if (
                    relay_failed
                    or (egress_proc is not None and egress_proc.poll() is not None)
                    or linux.poll() is not None
                    or select.select([linux.stdout], [], [], 0.15)[0]
                ):
                    if relay_failed and mux_relay.fatal_error is not None:
                        print(f"MUX relay failed: {mux_relay.fatal_error}", flush=True)
                    else:
                        print("Shared VM stopped unexpectedly", flush=True)
                    # A lost companion must never kill Finder or native documents.
                    run.stop_linux(linux)
                    disconnect()
                    while mac.poll() is None and not cancel.signum:
                        time.sleep(0.2)
                    return 1
            return 128 + cancel.signum if cancel.signum else mac.returncode
        finally:
            cancel.signum = signal.SIGTERM
            disconnect()


def digest(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def shortcuts(work, build, repo, selected, pins):
    from icons import decorate

    name = "build/UnclassicApp.bin"
    if name not in pins or not (build / name).is_file():
        raise SystemExit("Missing shared launcher. Rebuild with applications/build.sh")
    return [
        decorate(work, build / name, *repo, slot=slot, app_digest=pins[name])
        for slot in selected
    ]


def build_pins(build):
    return {
        name: h
        for h, name in (r.split() for r in (build / "pins").read_text().splitlines())
    }


def selected_app_ids(args, selected) -> tuple[str, ...]:
    """Return manifest app IDs enabled for this session selection."""
    if selected is None:
        return ("firefox", "galculator")
    ids: list[str] = []
    if "W" in selected:
        ids.append("firefox")
    if "C" in selected:
        ids.append("galculator")
    if getattr(args, "editors", None):
        ids.extend(documents.selected_editors(args.editors).values())
    return tuple(ids)


def channels(args, selected):
    # Non-graphical channels only; graphical apps multiplex over uc.mux + uc3.
    slots = "N" if selected is None else ("T" if selected.endswith("T") else "")
    return slots + ("D" if getattr(args, "volumes", False) else "")


def prepare(args, rec, work, selected=None, *, companion=False):
    # All local build inputs and the approved package are chosen by the host.
    pins = build_pins(args.build)
    center = getattr(args, "center", None)
    if center and center.slots != selected:
        raise ValueError("selection mismatch")
    shell = bool(selected and selected.endswith("T"))
    if selected is not None and (
        rec
        or (
            selected not in ("W", "C", "WC", "WT", "CT", "WCT")
            and not (center and selected == "T")
        )
    ):
        raise ValueError("unknown managed profile")
    sharing = getattr(args, "volumes", False)
    if sharing and not (center and shell):
        raise ValueError("sharing requires the dedicated Software Center profile")
    app_ids = selected_app_ids(args, selected)
    if app_ids and "uc-mux" not in pins and "helper" in pins:
        raise ValueError(
            "legacy UnClassic helper kit is retired; rebuild with applications/build.sh"
        )
    required = []
    if app_ids:
        required += ["uc-mux", "build/UnclassicApp.bin"]
    if rec:
        required.append("build/LinuxNotes.bin")
    if shell:
        required += ["terminal", "build/Terminal.bin"]
    if center:
        required.append("build/SoftwareCenter.bin")
    if sharing:
        required += ["volume", "build/VolumeShare.bin"]
    for name in required:
        if name not in pins:
            raise SystemExit("Missing build pin. Rebuild with applications/build.sh")
        if digest(args.build / name) != pins[name]:
            raise ValueError(name)
    if rec and pins["Notes-" + str(rec["version"])] != rec["digest"]:
        raise ValueError("unknown Notes build")
    assets = work / "assets"
    assets.mkdir()
    for path in [args.repo, args.site]:
        if digest(path[0]) != path[1]:
            raise ValueError("media digest mismatch")
    if app_ids:
        alpine_stage.verify_wayvnc_repo(args.repo[0])
    workspace = (
        sharing
        and (
            companion
            or (
                getattr(args, "action", None) == "workspace"
                and getattr(args, "workspace_disk", None) is not None
            )
        )
        and center
        and center.library is not None
    )
    editors = getattr(args, "editors", None)
    additions = []
    repo = args.repo[0]
    if editors is not None:
        documents.selected_editors(editors)
        if not workspace:
            raise ValueError("documents require an approved workspace")
        repo, additions = documents.media(work, args)
    (assets / "repo.tar").symlink_to(repo.resolve())
    (assets / "site.tar").symlink_to(args.site[0].resolve())
    profile_code = (
        ("MUX" if app_ids else "")
        + ("N" if rec else "")
        + ("T" if shell else "")
        + ("D" if sharing else "")
    )
    profile = work / "profile"
    profile.write_text(profile_code)
    extra = [("terminal", args.build / "terminal")] if shell else []
    extra.extend(additions)
    if shell and editors is not None:
        sentinel = work / "managed-terminal"
        sentinel.write_bytes(b"")
        extra.append(("managed-terminal", sentinel))
    if app_ids:
        manifest_file = work / "manifest"
        manifest_file.write_bytes(render_mux_manifest(app_ids))
        pkgs = []
        for app_id in app_ids:
            spec = MUX_MANIFEST[app_id]
            pkgs.append(spec.package)
            pkgs.extend(spec.dependencies)
        pkg_file = work / "manifest-packages"
        pkg_file.write_text("\n".join(dict.fromkeys(pkgs)) + "\n")
        extra += [
            ("uc-mux", args.build / "uc-mux"),
            ("manifest", manifest_file),
            ("manifest-packages", pkg_file),
        ]
    if getattr(args, "shell_archive", None):
        # A stale launch namespace must not change the shell of a
        # legacy volumes session, even with a valid archive.
        if (
            not shell
            or not center
            or center.library is None
            or (sharing and not workspace)
        ):
            raise ValueError("Bash requires the library terminal")
        archive, pin = args.shell_archive
        if digest(archive) != pin:
            raise ValueError("shell archive changed")
        extra.append(("shell.tar", archive))
        extra.append(("inputrc", HERE / "terminal/inputrc"))
    if center and center.library is not None:
        state_root = getattr(args, "state", None)
        prefs = (
            app_prefs.load(state_root / ".uc-packages")
            if state_root is not None and (state_root / ".uc-packages").is_dir()
            else app_prefs.defaults()
        )
        if "galculator" in app_ids or editors:
            rendered = app_prefs.render_platinum_css(PLATINUM[1].read_bytes(), prefs)
            if rendered == PLATINUM[1].read_bytes():
                extra.append(PLATINUM)
            else:
                css_path = work / "platinum.css"
                css_path.write_bytes(rendered)
                extra.append(("platinum.css", css_path))
        if "galculator" in app_ids:
            calc_conf = work / "galculator.conf"
            calc_conf.write_bytes(app_prefs.render_galculator_conf(prefs))
            extra.append(("galculator.conf", calc_conf))
        if "firefox" in app_ids:
            fx_js = app_prefs.render_firefox_user_js(prefs)
            if fx_js:
                fx_path = work / "firefox-prefs.js"
                fx_path.write_bytes(fx_js)
                extra.append(("firefox-prefs.js", fx_path))
    if sharing:
        extra.append(("volume", args.build / "volume"))
    if rec:
        extra.append(("notes", Path(rec["binary"])))
    tar_entries = [
        ("profile", profile),
        ("start.sh", HERE / "start.sh"),
        *extra,
    ]
    with tarfile.open(assets / "helper.tar", "x", format=tarfile.USTAR_FORMAT) as tar:
        for name, path in tar_entries:
            with path.open("rb") as src:
                entry = tarfile.TarInfo(name)
                entry.size = os.fstat(src.fileno()).st_size
                entry.mode = (
                    0o755
                    if name in ("uc-mux", "notes", "terminal", "volume")
                    else 0o600
                    if name == "manifest"
                    else 0o644
                )
                tar.addfile(entry, src)
    apps, editor_images = (
        documents.mux_shortcuts_with_images(
            work,
            args.build,
            args.repo,
            pins["build/UnclassicApp.bin"],
            app_ids,
            editor_archives=editors,
            volume_share=bool(sharing),
        )
        if app_ids
        else ([], [])
    )
    if selected:
        images = (
            editor_images[-len(documents.selected_editors(editors)) :]
            if editors
            else None
        )
        if shell:
            from icons.terminal import shortcut

            name = "build/Terminal.bin"
            apps.append(shortcut(work, args.build / name, pins[name]))
        if center:
            from icons.native import shortcut as store_shortcut

            apps.insert(
                0,
                store_shortcut(
                    work,
                    args.build,
                    pins["build/SoftwareCenter.bin"],
                    args.repo,
                    center.versions,
                    center.library,
                    images,
                ),
            )
        if sharing:
            from icons.terminal import volume_shortcut

            name = "build/VolumeShare.bin"
            apps.append(volume_shortcut(work, args.build / name, pins[name]))
        return apps
    return apps + [notebook.shortcut(work, rec, args.build / "build/LinuxNotes.bin")]


def main():
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ["system", "boot", "live", "state", "build"]:
        parser.add_argument("--" + name, required=True, type=Path)
    for name in ["repo", "site"]:
        parser.add_argument(
            "--" + name, required=True, nargs=2, metavar=("TAR", "SHA256")
        )
    parser.add_argument("--vnc", action="store_true")
    parser.add_argument("--mux", nargs="+", help="Launch manifest app IDs over uc.mux + uc3")
    parser.add_argument("--online", action="store_true", help="Enable host-enforced public egress proxy (uc-egress)")
    parser.add_argument("--timeout", type=int, default=900)
    args = parser.parse_args()
    args.repo[0] = Path(args.repo[0])
    args.site[0] = Path(args.site[0])
    cancel = run.admission(gui=not args.vnc)
    if args.mux:
        return mux_launch(args, cancel, tuple(args.mux))
    return launch(args, cancel)


def _unlink_owned_socket(dir_fd: int, name: str, st_dev: int, st_ino: int) -> None:
    try:
        cur = os.lstat(name, dir_fd=dir_fd)
    except FileNotFoundError:
        return
    if cur.st_dev == st_dev and cur.st_ino == st_ino and stat.S_ISSOCK(cur.st_mode):
        try:
            os.unlink(name, dir_fd=dir_fd)
        except FileNotFoundError:
            pass


def _bind_unix_socket(
    stack: ExitStack, directory: Path, name: str, *, backlog: int = 16
) -> socket.socket:
    if "/" in name or name in ("", ".", ".."):
        raise ValueError("socket name must be a single path component")
    no_follow = getattr(os, "O_NOFOLLOW", 0)
    dir_fd = os.open(directory, os.O_RDONLY | os.O_DIRECTORY | no_follow)
    stack.callback(os.close, dir_fd)
    dir_st = os.fstat(dir_fd)
    if (
        not stat.S_ISDIR(dir_st.st_mode)
        or dir_st.st_uid != os.geteuid()
        or (dir_st.st_mode & 0o077) != 0
    ):
        raise RuntimeError("socket directory must be a private directory owned by user")

    sock_path = directory / name
    if len(os.fsencode(str(sock_path))) >= 104:
        raise ValueError(f"Unix socket path exceeds 103 bytes: {sock_path}")

    # Serialize competing binders in the same directory and verify socket
    # identity via dir_fd immediately before any unlink.
    lock_fd = os.open(
        ".uc-bind.lock",
        os.O_CREAT | os.O_RDWR | no_follow,
        0o600,
        dir_fd=dir_fd,
    )
    try:
        lock_st = os.fstat(lock_fd)
        if not stat.S_ISREG(lock_st.st_mode) or lock_st.st_uid != os.geteuid():
            raise RuntimeError("socket directory lock file must be a user-owned regular file")
        fcntl.flock(lock_fd, fcntl.LOCK_EX)
        try:
            st = os.lstat(name, dir_fd=dir_fd)
        except FileNotFoundError:
            st = None
        if st is not None:
            if not stat.S_ISSOCK(st.st_mode) or st.st_uid != os.geteuid():
                raise RuntimeError("refusing to replace non-socket or unowned path")
            probe = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            live = True
            try:
                probe.setblocking(False)
                probe.connect(str(sock_path))
            except FileNotFoundError:
                live = False
            except ConnectionRefusedError:
                live = False
            except OSError as exc:
                if exc.errno in (errno.ECONNREFUSED, errno.ENOENT):
                    live = False
            finally:
                probe.close()
            if live:
                raise RuntimeError("live listener already active")
            cur = os.lstat(name, dir_fd=dir_fd)
            if cur.st_dev != st.st_dev or cur.st_ino != st.st_ino or not stat.S_ISSOCK(cur.st_mode):
                raise RuntimeError("socket path changed concurrently")
            os.unlink(name, dir_fd=dir_fd)

        s = stack.enter_context(socket.socket(socket.AF_UNIX, socket.SOCK_STREAM))
        s.bind(str(sock_path))
        os.chmod(sock_path, 0o600)
        s.listen(backlog)
        bound_st = os.lstat(name, dir_fd=dir_fd)
        if not stat.S_ISSOCK(bound_st.st_mode) or bound_st.st_uid != os.geteuid():
            raise RuntimeError("bound socket identity mismatch")
        stack.callback(_unlink_owned_socket, dir_fd, name, bound_st.st_dev, bound_st.st_ino)
        return s
    finally:
        os.close(lock_fd)


def bind_uc3(
    stack: ExitStack, work: Path, *, runtime_dir: Path | None = None
) -> list[socket.socket]:
    """Bind validated runtime / work 'uc3' listeners for FE67 v3 clients."""
    dirs: list[Path] = []
    if runtime_dir is not None:
        dirs.append(runtime_dir)
    else:
        env_dir = os.environ.get("NS_UNCLASSIC_DIR")
        if env_dir:
            p = Path(env_dir)
            if p.is_dir():
                dirs.append(p)
    if all(d.resolve() != work.resolve() for d in dirs):
        dirs.append(work)
    return [_bind_unix_socket(stack, d, "uc3", backlog=16) for d in dirs]


def prepare_mux(args, work: Path, app_ids=("firefox", "geany"), *, shells=False, volumes=False):
    """Stage uc-mux, host-approved manifest, and generic UPrf v2 MacBinary shortcuts."""
    pins = build_pins(args.build)
    required = ["uc-mux", "build/UnclassicApp.bin"]
    if shells:
        required += ["terminal", "build/Terminal.bin"]
    if volumes:
        required += ["volume", "build/VolumeShare.bin"]
    for name in required:
        if name not in pins:
            raise SystemExit("Missing build pin. Rebuild with applications/build.sh")
        if digest(args.build / name) != pins[name]:
            raise ValueError(name)
    for path in (args.repo, args.site):
        if digest(path[0]) != path[1]:
            raise ValueError("media digest mismatch")
    alpine_stage.verify_wayvnc_repo(args.repo[0])
    for app_id in app_ids:
        if app_id not in MUX_MANIFEST:
            raise ValueError(f"unapproved manifest app: {app_id}")

    assets = work / "assets"
    assets.mkdir()
    (assets / "repo.tar").symlink_to(args.repo[0].resolve())
    (assets / "site.tar").symlink_to(args.site[0].resolve())

    suffix = ("T" if shells else "") + ("D" if volumes else "")
    profile = work / "profile"
    profile.write_text("MUX" + suffix)
    manifest_file = work / "manifest"
    manifest_file.write_bytes(render_mux_manifest(app_ids))
    pkgs = []
    for app_id in app_ids:
        spec = MUX_MANIFEST[app_id]
        pkgs.append(spec.package)
        pkgs.extend(spec.dependencies)
    pkg_file = work / "manifest-packages"
    pkg_file.write_text("\n".join(dict.fromkeys(pkgs)) + "\n")

    extra = [PLATINUM]
    if shells:
        extra.append(("terminal", args.build / "terminal"))
    if volumes:
        extra.append(("volume", args.build / "volume"))

    with tarfile.open(assets / "helper.tar", "x", format=tarfile.USTAR_FORMAT) as tar:
        for name, path in [
            ("uc-mux", args.build / "uc-mux"),
            ("profile", profile),
            ("manifest", manifest_file),
            ("manifest-packages", pkg_file),
            ("start.sh", HERE / "start.sh"),
        ] + extra:
            with path.open("rb") as src:
                entry = tarfile.TarInfo(name)
                entry.size = os.fstat(src.fileno()).st_size
                entry.mode = (
                    0o755
                    if name in ("uc-mux", "terminal", "volume")
                    else 0o600
                    if name == "manifest"
                    else 0o644
                )
                tar.addfile(entry, src)

    apps = documents.mux_shortcuts(
        work,
        args.build,
        args.repo,
        pins["build/UnclassicApp.bin"],
        app_ids,
        volume_share=bool(volumes),
    )
    if shells:
        from icons.terminal import shortcut

        apps.append(shortcut(work, args.build / "build/Terminal.bin", pins["build/Terminal.bin"]))
    if volumes:
        from icons.terminal import volume_shortcut

        apps.append(volume_shortcut(work, args.build / "build/VolumeShare.bin", pins["build/VolumeShare.bin"]))
    return apps


def mux_launch(args, cancel, app_ids=("firefox", "geany"), *, owner=None):
    with ExitStack() as stack:
        if owner is None:
            lock = stack.enter_context((args.state / "lease").open("a"))
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        work = Path(
            stack.enter_context(
                tempfile.TemporaryDirectory(dir="/tmp", prefix="uc-apps-")
            )
        )
        apps = prepare_mux(args, work, app_ids)
        if owner is None:
            clone, exchange = session_media(work, apps, args, folder=True)
            cmd = run.application_command(args, work, clone, exchange)
        else:
            run.gallery(work, apps, folder=True, show_apps=True)
            cmd = None
        listeners = {"uc3": bind_uc3(stack, work)}
        if cancel.signum:
            return 130
        return shared(work, cmd, listeners, cancel, args, None, owner=owner, app_ids=app_ids)


def launch(args, cancel, selected=None, *, owner=None):
    with ExitStack() as stack:
        rec = None
        if selected is None:
            rec = catalog.current(args.state)
            if not rec or not rec["visible"]:
                raise SystemExit("Install and show Linux Notes first")
            rec = stack.enter_context(catalog.pin(args.state, rec["token"]))
            if not rec["visible"]:
                raise SystemExit("Notes is hidden")
        # Companion installations hold their own exclusive runtime and
        # package directory locks from verification through teardown.
        if owner is None:
            lock = stack.enter_context((args.state / "lease").open("a"))
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        work = Path(
            stack.enter_context(
                tempfile.TemporaryDirectory(dir="/tmp", prefix="uc-apps-")
            )
        )
        apps = prepare(args, rec, work, selected, companion=owner is not None)
        app_ids = selected_app_ids(args, selected)
        if owner is None:
            clone, exchange = session_media(work, apps, args, folder=bool(selected))
            cmd = run.application_command(args, work, clone, exchange)
        else:
            run.gallery(work, apps, folder=True, show_apps=True)
            cmd = None
        rt_dir = getattr(args, "runtime_dir", None)
        runtime_dir = Path(rt_dir) if rt_dir is not None else None
        socket_dir = runtime_dir if runtime_dir is not None else work
        listeners = {}
        if app_ids:
            listeners["uc3"] = bind_uc3(stack, work, runtime_dir=runtime_dir)
        for slot in channels(args, selected):
            # Linux keeps its T port. A distinct private socket opts only
            # this workspace into the explicit-detach bridge.
            endpoint = "U" if slot == "T" and getattr(args, "editors", None) else slot
            listeners[slot] = _bind_unix_socket(stack, socket_dir, endpoint, backlog=1)
        if cancel.signum:
            return 130
        return shared(
            work,
            cmd,
            listeners,
            cancel,
            args,
            rec,
            owner=owner,
            app_ids=app_ids,
            socket_dir=socket_dir,
        )


if __name__ == "__main__":
    sys.exit(main())
