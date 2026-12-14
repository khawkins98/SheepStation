"""Run a fixed set of application channels on one disposable offline Alpine guest."""

import argparse
import fcntl
import hashlib
import os
import re
import select
import signal
import socket
import subprocess as sp
import sys
import tarfile
import tempfile
import threading
import time
from contextlib import ExitStack, closing, contextmanager
from pathlib import Path

import app_prefs
import catalog
import documents
import console
import notebook
import rfb_relay
import volumes
from codec import Colour
from mousepad.profiles import MUX_MANIFEST, render_mux_manifest
from records import record as print
from tracking import MenuClock

HERE = Path(__file__).resolve().parent
# Stage the same trusted GTK rules with either bootstrap. Keep them out of
# the approved package archive and the reusable installation layer.
PLATINUM = ("platinum.css", HERE / "platinum.css")
sys.path.insert(0, str(HERE.parent))
import run
import wayland_bridge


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

# Shared Firefox has a larger menu than the standalone browser. Keep the
# extra chords local to this transport and out of the Calculator slot.
FIREFOX_ACTIONS = frozenset(
    b"UW KEY " + name + b" 0"
    for name in b"location find next all undo cut copy paste".split()
)


def shared_allowed(request, browser):
    return (browser and bytes(request) in FIREFOX_ACTIONS) or wayland_bridge.allowed(
        request, browser
    )


def relay(
    mac,
    linux,
    pipe,
    peer,
    cancel,
    browser,
    slot,
    attempt,
    *,
    allowed=shared_allowed,
    telemetry=None,
):
    last = time.monotonic()
    with peer:
        peer.setblocking(False)
        pipe.setblocking(False)
        to_mac, line = bytearray(), bytearray()
        commands = bytearray()
        frames = Colour()
        frames.slot, frames.attempt = slot, attempt
        pending = None
        print("UnClassic attached", flush=True)
        while not cancel.signum and mac.poll() is None and linux.poll() is None:
            if menu.expired(last, time.monotonic()):
                raise TimeoutError("orphaned application")
            reads, writes = [pipe, peer], []
            if to_mac:
                writes.append(peer)
            ready, writable, _ = select.select(reads, writes, [], 0.25)
            for stream in ready:
                chunk = os.read(stream.fileno(), 4096)
                if stream is pipe and (not chunk or pending is not None):
                    raise ValueError("frame stream closed or exceeded credit")
                if not chunk:
                    if commands:
                        raise ValueError("partial command on detach")
                    print("Mac peer closed", slot, flush=True)
                    return
                if stream is peer:
                    commands.extend(chunk)
                    while b"\n" in commands:
                        request, _, commands = commands.partition(b"\n")
                        last = time.monotonic()
                        if request == b"UW PING 0":
                            continue
                        if request in (b"UW MENU 1", b"UW MENU 0"):
                            if request.endswith(b"1"):
                                menu.begin((slot, attempt), last)
                            else:
                                menu.finish((slot, attempt), last)
                            print(
                                "TRACK", slot, attempt, request[-1:], last, flush=True
                            )
                            continue
                        if re.fullmatch(rb"UW ACK [1-9][0-9]{0,9} 0", request):
                            if to_mac or pending != int(request.split()[2]):
                                raise ValueError("unexpected credit")
                            pending = None
                            print(
                                "DRAW",
                                slot,
                                attempt,
                                int(request.split()[2]),
                                time.monotonic(),
                                flush=True,
                            )
                        elif not allowed(request, browser):
                            print(
                                "Invalid Wayland command. Disconnecting.",
                                file=sys.stderr,
                            )
                            raise ValueError("invalid record")
                        # Never concatenate a prefix with the next control record.
                        send_record(pipe, request + b"\n")
                    if len(commands) > 40:
                        print(
                            "Oversized Wayland command. Disconnecting.", file=sys.stderr
                        )
                        raise ValueError("oversized record")
                else:
                    # The dedicated port only carries complete, credited RGB records.
                    line.extend(chunk)
                    while b"\n" in line:
                        record, _, line = line.partition(b"\n")
                        if record.startswith(b"UE ") and slot in documents.ALL_EDITORS:
                            if (
                                not frames.revision
                                or line
                                or pending is not None
                                or to_mac
                                or telemetry is None
                                or telemetry.pending
                                or record != f"UE CLOSED {telemetry.pid}".encode()
                            ):
                                raise ValueError("unconfirmed editor exit")
                            # Sequence zero is reserved. Keep the read side open
                            # briefly so a concurrent Classic ping cannot mask
                            # this final record with a broken-pipe error.
                            peer.settimeout(1)
                            peer.sendall(bytes(4) + b"DONE")
                            print("CLOSED", slot, attempt, telemetry.pid, flush=True)
                            # Readability may just be a late key or ping.
                            # Only EOF confirms detach. The normal menu
                            # allowance applies without extending on input.
                            sent = time.monotonic()
                            while (
                                not cancel.signum
                                and mac.poll() is None
                                and linux.poll() is None
                                and not menu.expired(sent, time.monotonic())
                            ):
                                if select.select([peer], [], [], 0.2)[
                                    0
                                ] and not peer.recv(4096):
                                    break
                            return
                        if telemetry is not None and telemetry(
                            record, frames.revision + 1
                        ):
                            continue
                        if not record.startswith(b"UR "):
                            print("Unexpected Linux output, detaching", flush=True)
                            raise ValueError("invalid record")
                        if pending is not None or line:
                            raise ValueError("invalid record")
                        to_mac.extend(frames.apply(record))
                        pending = frames.revision
                    if len(line) > 800000:
                        raise ValueError("oversized record")
            for stream in writable:
                buf = to_mac
                del buf[: os.write(stream.fileno(), buf)]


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


def send_record(port, record):
    port.settimeout(2)
    try:
        port.sendall(record)
    except OSError:
        port.close()
        raise
    finally:
        if port.fileno() >= 0:
            port.setblocking(False)


def end_slot(port, n):
    # A worker may have died halfway through one compressed image. END
    # follows a fresh newline after the sole output writer has drained.
    port.settimeout(2)
    port.sendall(f"STOP {n}\n".encode())
    marker = f"\nEND {n}\n".encode()
    deadline = time.monotonic() + 11
    tail = b""
    size = 0
    while time.monotonic() < deadline and size < 810000:
        if not select.select([port], [], [], 0.25)[0]:
            continue
        chunk = port.recv(16384)
        if not chunk:
            raise EOFError("no retirement barrier")
        size += len(chunk)
        data = tail + chunk
        start = data.find(b"\nEND ")
        if start >= 0:
            control = data[start:]
            if not marker.startswith(control):
                raise ValueError("unexpected retirement record")
            if control == marker:
                return
            tail = control
        else:
            tail = data[-5:]
    raise TimeoutError("retirement barrier absent")


def slot_worker(slot, listener, mac, cancel, linux, port):
    # Close the backlog on every exit. A late Finder launch should get
    # a failed connect, never wait on a worker that has already gone.
    with listener:
        _serve_slot(slot, listener, mac, cancel, linux, port)


def _serve_slot(slot, listener, mac, cancel, linux, port):
    browser = slot == "W"
    for attempt in range(1, 13):
        while not cancel.signum and mac.poll() is None and linux.poll() is None:
            if select.select([listener], [], [], 0.2)[0]:
                break
        else:
            return
        peer, _ = listener.accept()
        print("LAUNCH", slot, attempt, flush=True)
        try:
            with peer, closing(select.kqueue()) as queue:
                event = select.kevent(
                    peer.fileno(),
                    filter=select.KQ_FILTER_READ,
                    flags=select.KQ_EV_ADD | select.KQ_EV_ENABLE,
                )
                queue.control([event], 0, 0)

                def dead():
                    return (
                        cancel.signum
                        or mac.poll() is not None
                        or any(
                            e.flags & select.KQ_EV_EOF
                            for e in queue.control(None, 1, 0)
                        )
                    )

                port.settimeout(2)
                send_record(port, f"GO {attempt}\n".encode())
                started = line_from(port, 8, dead)
                if not re.fullmatch(
                    rb"START " + str(attempt).encode() + rb" [1-9][0-9]*", started
                ):
                    raise ValueError("wrong generation")
                print("WORKER", slot, attempt, started.split()[-1].decode(), flush=True)
                app = line_from(port, 35 if slot == "L" else 25, dead)
                options = {}
                if slot in documents.ALL_EDITORS:
                    options = documents.relay_options(slot, app)
                else:
                    want = (
                        b"/usr/lib/firefox/firefox"
                        if browser
                        else b"/usr/bin/galculator"
                    )
                    if not re.fullmatch(rb"APP [1-9][0-9]* " + want, app):
                        raise ValueError("unexpected executable")
                    ready = line_from(port, 3, dead)
                    if ready != (b"UW READY WEB" if browser else b"UW READY"):
                        raise ValueError("wrong application or startup error")
                print("MAPPED", slot, attempt, app.decode(), flush=True)
                relay(mac, linux, port, peer, cancel, browser, slot, attempt, **options)
        except InterruptedError:
            print("EARLY", slot, attempt, flush=True)
        except Exception as e:
            print("RETIRED", slot, attempt, type(e).__name__, str(e)[:100], flush=True)
        finally:
            menu.finish((slot, attempt), time.monotonic())
        try:
            end_slot(port, attempt)
        except Exception as e:
            port.close()
            print("QUARANTINE", slot, attempt, type(e).__name__, flush=True)
            break
        print("STOP", slot, attempt, "active_same_uid=0", flush=True)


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


def shared(work, cmd, listeners, cancel, args, rec, *, owner=None):
    launch = run.linux_args(args.boot, work, False, args.live, work / "assets", True)
    if "L" in listeners:
        launch[launch.index("-m") + 1] = "6144M"
    launch += ["-device", "virtio-serial-device,id=ucport"]
    from contextlib import ExitStack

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

    with ExitStack() as stack:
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
        linux = stack.enter_context(
            sp.Popen(
                launch,
                pass_fds=tuple(s.fileno() for s in ends),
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
        bootstrap(linux, cancel)
        if cancel.signum:
            return 130
        mux_relay = None
        if use_mux:
            mux_relay = rfb_relay.MuxRelay(
                ports["mux"],
                uc3_listeners,
                manifest=MUX_MANIFEST,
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
            service = stack.enter_context(socket.socket(socket.AF_UNIX))
            service.bind(str(work / "S"))
            service.listen(2)
        stop = threading.Event()
        # In library Macs the GUI owns the actual disk and emulator. Only
        # its pipe lifetime is exposed here. Never spawn or signal that Mac.
        mac = owner if owner is not None else stack.enter_context(mac_session(args, cmd))
        if mux_relay is not None:
            mux_relay.mac = mac
            mux_relay.linux = linux
        threads = []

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
                t = threading.Thread(target=mux_relay.serve, args=(stop,))
                t.start()
                threads.append(t)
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
                s = listeners[slot]
                worker = threading.Thread(
                    target=slot_worker, args=(slot, s, mac, cancel, linux, ports[slot])
                )
                worker.start()
                threads.append(worker)
            if owner is not None:
                owner.ready(work)
            while mac.poll() is None and not cancel.signum:
                if (
                    linux.poll() is not None
                    or select.select([linux.stdout], [], [], 0.15)[0]
                ):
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


def channels(args, selected):
    # The helper profile, listener order and virtio ports must agree.
    slots = selected or "WCN"
    if getattr(args, "editors", None):
        slots = (
            slots.removesuffix("T")
            + "".join(documents.selected_editors(args.editors))
            + "T"
        )
    return slots + ("D" if getattr(args, "volumes", False) else "")


def prepare(args, rec, work, selected=None, *, companion=False):
    # All local build inputs and the approved package are chosen by the host.
    files = [
        "helper",
        "build/LinuxNotes.bin",
        "build/UnclassicWeb.bin",
        "build/UnclassicCalc.bin",
    ]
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
    required = ["helper"] if selected else files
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
    profile = work / "profile"
    profile.write_text(channels(args, selected))
    extra = [("terminal", args.build / "terminal")] if shell else []
    extra.extend(additions)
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
        if "C" in selected or editors:
            rendered = app_prefs.render_platinum_css(PLATINUM[1].read_bytes(), prefs)
            if rendered == PLATINUM[1].read_bytes():
                extra.append(PLATINUM)
            else:
                css_path = work / "platinum.css"
                css_path.write_bytes(rendered)
                extra.append(("platinum.css", css_path))
        if "C" in selected:
            calc_conf = work / "galculator.conf"
            calc_conf.write_bytes(app_prefs.render_galculator_conf(prefs))
            extra.append(("galculator.conf", calc_conf))
        if "W" in selected:
            fx_js = app_prefs.render_firefox_user_js(prefs)
            if fx_js:
                fx_path = work / "firefox-prefs.js"
                fx_path.write_bytes(fx_js)
                extra.append(("firefox-prefs.js", fx_path))
    if sharing:
        extra.append(("volume", args.build / "volume"))
    if rec:
        extra.append(("notes", Path(rec["binary"])))
    with tarfile.open(assets / "helper.tar", "x", format=tarfile.USTAR_FORMAT) as tar:
        for name, path in [
            ("helper", args.build / "helper"),
            ("profile", profile),
            ("start.sh", HERE / "start.sh"),
            ("sway.conf", HERE.parent / "waylinux/sway.conf"),
        ] + extra:
            with path.open("rb") as src:
                entry = tarfile.TarInfo(name)
                entry.size = os.fstat(src.fileno()).st_size
                entry.mode = (
                    0o755
                    if name
                    in ("helper", "notes", "terminal", "volume", "library-helper")
                    else 0o644
                )
                tar.addfile(entry, src)
    if selected:
        apps = shortcuts(work, args.build, args.repo, selected.removesuffix("T"), pins)
        images = None
        if editors:
            clients, images = documents.shortcuts(
                work, args.build, pins["build/UnclassicApp.bin"], editors
            )
            apps.extend(clients)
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
    return [args.build / n for n in files[2:]] + [
        notebook.shortcut(work, rec, args.build / files[1])
    ]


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
    parser.add_argument("--timeout", type=int, default=900)
    args = parser.parse_args()
    args.repo[0] = Path(args.repo[0])
    args.site[0] = Path(args.site[0])
    cancel = run.admission(gui=not args.vnc)
    if args.mux:
        return mux_launch(args, cancel, tuple(args.mux))
    return launch(args, cancel)


def bind_uc3(stack, work: Path) -> list[socket.socket]:
    """Bind $NS_UNCLASSIC_DIR/uc3 (if set) and work / 'uc3' for FE67 v3 clients."""
    dirs = [work]
    env_dir = os.environ.get("NS_UNCLASSIC_DIR")
    if env_dir:
        p = Path(env_dir)
        if p.is_dir() and p.resolve() != work.resolve():
            dirs.append(p)
    listeners = []
    for d in dirs:
        sock_path = d / "uc3"
        if sock_path.exists():
            sock_path.unlink()
        s = stack.enter_context(socket.socket(socket.AF_UNIX, socket.SOCK_STREAM))
        s.bind(str(sock_path))
        s.listen(16)
        listeners.append(s)
    return listeners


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
        work, args.build, args.repo, pins["build/UnclassicApp.bin"], app_ids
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
                tempfile.TemporaryDirectory(dir="/tmp", prefix="uc-mux-")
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
        return shared(work, cmd, listeners, cancel, args, None, owner=owner)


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
        if owner is None:
            clone, exchange = session_media(work, apps, args, folder=bool(selected))
            cmd = run.application_command(args, work, clone, exchange)
        else:
            run.gallery(work, apps, folder=True, show_apps=True)
            cmd = None
        listeners = {}
        for slot in channels(args, selected):
            s = stack.enter_context(socket.socket(socket.AF_UNIX))
            # Linux keeps its T port. A distinct private socket opts only
            # this workspace into the explicit-detach bridge.
            endpoint = "U" if slot == "T" and getattr(args, "editors", None) else slot
            s.bind(str(work / endpoint))
            s.listen(1)
            listeners[slot] = s
        if cancel.signum:
            return 130
        return shared(work, cmd, listeners, cancel, args, rec, owner=owner)


if __name__ == "__main__":
    sys.exit(main())
