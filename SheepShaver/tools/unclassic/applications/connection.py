"""Manage the development app's connection to a host-provisioned workspace.

The kit and checkout are trusted host inputs. Neither the webview nor the
guests choose paths, launch arguments or environment variables.
"""

from contextlib import contextmanager
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import secrets
import subprocess
import sys

HERE = Path(__file__).resolve().parent
if __name__ == "__main__":
    sys.path.insert(0, str(HERE))  # The app invokes this script with Python -I.
import catalog
import workspace


@contextmanager
def directory(path, *, wait=False):
    fd = os.open(path, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        info = os.fstat(fd)
        if info.st_uid != os.geteuid() or info.st_mode & 0o077:
            raise ValueError("private workspace required")
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | (0 if wait else fcntl.LOCK_NB))
        except BlockingIOError:
            yield None
        else:
            yield fd
    finally:
        os.close(fd)


def prepared(kit, state, *, raw=None):
    if raw is None:
        raw = catalog._read(kit / "kit.json", 8192)
    config = json.loads(raw)
    desktop = config.pop("documents", False) if isinstance(config, dict) else None
    if type(desktop) is not bool or set(config) != {
        "boot",
        "live",
        "system",
        "site",
        "sha256",
    }:
        raise ValueError("invalid kit")
    catalog._hex(config["sha256"], r"[a-f0-9]{64}")
    args = ["--build", str(kit), "--state", str(state)]
    if desktop:
        args.append("--documents")
    files = [kit / "pins", kit / "trials/pins", state / ".uc-packages/active.json"]
    for key in ("boot", "live", "system", "site"):
        path = Path(config[key])
        if not path.is_absolute():
            raise ValueError("absolute input required")
        files.extend(
            [path / "vmlinuz-virt", path / "initramfs-virt"]
            if key == "boot"
            else [path]
        )
        args.extend(["--" + key, str(path)])
    if not all(path.is_file() for path in files):
        raise ValueError("missing workspace input")
    # Require an existing disk. A disconnected drive or moved library must
    # never silently look like a new, empty installation.
    disk = workspace.disk_identity(
        state / ".uc-packages/workspace.dsk", Path(config["system"])
    )
    identity = hashlib.sha256(raw + disk.encode()).hexdigest()
    return identity, [*args, config["sha256"], "--workspace-id", disk]


def receipt_prefix(kit):
    info = kit.lstat()
    if not kit.is_dir() or kit.is_symlink():
        raise ValueError("unexpected workspace directory")
    return f"{info.st_dev}.{info.st_ino} ".encode()


def installed_identity(kit):
    record = catalog._read(kit.parent / "installed", 128)
    prefix = receipt_prefix(kit)
    if not record.startswith(prefix):
        raise ValueError("unexpected workspace folder")
    identity = record[len(prefix) :].decode("ascii")
    catalog._hex(identity, r"[0-9a-f]{64}")
    return identity


def admitted(kit, generation):
    # The boot and GUI leases may both have queued. Once the marker and
    # catalogue lock are held, linearize startup against Disable/Disconnect.
    # A later re-enable must never resurrect an older queued launch.
    with directory(kit, wait=True):
        try:
            record = catalog._read(kit / "sheepstation.connection", 128)
        except FileNotFoundError:
            return False
        identity, _ = prepared(kit, kit / "state")
        # A queued installer launch cannot outlive the separate receipt
        # that Settings needs to find it. Never take the parent lock here.
        if generation.startswith("installed-"):
            try:
                if identity != installed_identity(kit):
                    return False
            except (ValueError, OSError):
                return False
        return record == f"enabled {identity} {generation}\n".encode()


def supervise(kit, args):
    # This process inherits the state-directory lock across the GUI lease
    # wait. The normal launcher still owns admission and the catalogue lock.
    # A supervisor crash leaves an uncertain result, never a success.
    result = subprocess.run(
        [sys.executable, "-Eu", HERE / "packages.py", *args],
        env=dict(os.environ, NS_HOST_WAIT="10"),
    )
    if result.returncode == 0:
        (kit / "launch.pending").unlink()
    return result.returncode


def submit(kit, fd, args, generation):
    catalog._replace(kit / "launch.pending", generation.encode(), 0o600)
    with open(os.devnull, "wb") as sink:
        subprocess.Popen(
            [sys.executable, "-I", Path(__file__).resolve(), "--supervise", kit, *args],
            cwd=HERE,
            stdin=subprocess.DEVNULL,
            stdout=sink,
            stderr=sink,
            start_new_session=True,
            pass_fds=(fd,),
        )


def manage(kit, action):
    if not kit.is_absolute() or kit.resolve(strict=True) != kit:
        raise ValueError("canonical kit path required")
    with directory(kit, wait=True):
        if os.path.lexists(kit / "install.sha256") or os.path.lexists(
            kit / "installed"
        ):
            return installer(kit, action)
        return transition(kit, action)


def installer(parent, action):
    """The host supplies an offline bundle. Only Setup can create its disk."""
    kit = parent / "Workspace"
    receipt = parent / "installed"
    status = dict(
        connection="absent",
        ready=False,
        busy=False,
        problem=None,
        path=str(kit / "state"),
        install=True,
    )
    if os.path.lexists(receipt):
        # This marker outlives Disconnect. Losing an installation must not
        # silently trigger a fresh, empty replacement at the same path.
        try:
            original = installed_identity(kit)
        except (ValueError, OSError):
            status.update(
                install=False,
                problem="Restore the original workspace folder to reconnect. Your documents may be on its disk.",
            )
            return status
    else:
        if os.path.lexists(kit):
            status.update(
                install=False,
                problem="Setup found an existing workspace. Keep it intact and check its installation record.",
            )
            return status
        try:
            import provision

            source = parent / "Media"
            pin = (
                catalog._read(parent / "install.sha256", 65)
                .decode("ascii")
                .removesuffix("\n")
            )
            catalog._hex(pin, r"[0-9a-f]{64}")
            if action != "setup":
                status["ready"] = provision.probe(source, pin)
                return status
            provision.install(source, kit, pin)
            original, _ = prepared(kit, kit / "state")
            catalog._replace(receipt, receipt_prefix(kit) + original.encode(), 0o600)
        except (ValueError, OSError, ImportError):
            status["problem"] = (
                "Could not verify or install the offline workspace. Check the setup files and available storage."
            )
            return status
    with directory(kit, wait=True):
        return transition(kit, action, original=original)


def transition(kit, action, *, original=None):
    state = kit / "state"
    registration = kit / "sheepstation.connection"
    connection, bound = "absent", None
    try:
        record = catalog._read(registration, 128)
    except FileNotFoundError:
        pass
    else:
        match = re.fullmatch(
            rb"(enabled|disabled) ([0-9a-f]{64}) ((?:installed-)?[0-9a-f]{32})\n",
            record,
        )
        if not match:
            raise ValueError("invalid connection")
        connection, bound, generation = (part.decode() for part in match.groups())
    status = dict(
        path=str(state), connection=connection, busy=False, ready=False, problem=None
    )
    # Detach without needing any of the original media to remain online.
    if action == "uninstall":
        if bound:
            registration.unlink()
        status["connection"] = "absent"
        bound = None
    elif action == "disable" and connection == "enabled":
        catalog._replace(
            registration, f"disabled {bound} {generation}\n".encode(), 0o600
        )
        status["connection"] = "disabled"
    elif action not in ("status", "setup", "enable", "open"):
        raise ValueError("invalid action")
    try:
        identity, args = prepared(kit, state)
        if (bound and bound != identity) or (original and original != identity):
            raise ValueError("workspace changed")
        with directory(state) as fd:
            root = state / ".uc-packages"
            status["busy"] = fd is None
            if fd is not None and os.path.lexists(root / "workspace.in-use"):
                with directory(root) as available:
                    status["busy"] = available is None
                if not status["busy"] and os.path.lexists(root / "workspace.in-use"):
                    status["problem"] = (
                        "Check for a running Mac before recovering this workspace. See workspace recovery in docs/dev/UNCLASSIC.md."
                    )
                    return status
            status["ready"] = True
            if action == "open" and connection == "enabled" and not status["busy"]:
                submit(
                    kit,
                    fd,
                    [*args, "--connection", generation, "workspace"],
                    generation,
                )
                status["busy"] = True
            elif (
                not status["busy"]
                and connection == "enabled"
                and status["connection"] == "enabled"
                and (kit / "launch.pending").exists()
                and catalog._read(kit / "launch.pending", 48) == generation.encode()
            ):
                status["problem"] = (
                    "The host may be busy or the last session ended early. Check the workspace and try again."
                )
    except (OSError, ValueError, TypeError):
        status["problem"] = (
            "Workspace unavailable or changed. Check the prepared disk and media before reconnecting."
        )
        status["ready"] = False
        return status
    if (action, connection) in (("setup", "absent"), ("enable", "disabled")):
        generation = ("installed-" if original else "") + secrets.token_hex(16)
        catalog._replace(
            registration,
            f"enabled {identity} {generation}\n".encode(),
            0o600,
        )
        status["connection"] = "enabled"
    elif action == "open" and connection != "enabled" or action in ("setup", "enable"):
        raise ValueError("connection changed")
    return status


if __name__ == "__main__":
    os.umask(0o077)
    if sys.argv[1] == "--supervise":
        sys.exit(supervise(Path(sys.argv[2]), sys.argv[3:]))
    print(json.dumps(manage(Path(sys.argv[1]), sys.argv[2])))
