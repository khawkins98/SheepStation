"""Export a trusted stopped developer kit, or install its pinned offline bundle.

Export requires an independent SHA-256 of the known clean system disk.
Keep the manifest SHA-256 separately. A digest from an untrusted bundle
does not authenticate its contents. No workspace data is a setup input.
Use a fresh destination on the same APFS volume for each attempt.
"""

import argparse
from contextlib import contextmanager, ExitStack
import ctypes
import hashlib
import json
import mmap
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile

# Resolve the same pinned boot media as the launcher without importing it.
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
if __name__ == "__main__":
    sys.path.insert(0, str(Path(__file__).resolve().parent))

import catalog
import featured
import workspace
from alpine.images import INITRD, KERNEL, LIVE, verify_wayvnc_repo
from mousepad.profiles import EXPANDED, MANIFEST

# Desktop mode needs only the shared launchers and the document worker.
# Regenerate their pins instead of redistributing unrelated build products.
BUILDS = {
    "": (
        "uc-mux",
        "terminal",
        "volume",
        "build/UnclassicApp.bin",
        "build/SoftwareCenter.bin",
        "build/Terminal.bin",
        "build/VolumeShare.bin",
    ),
}
# Same fixed Alpine release as run.linux_args.
ALPINE = {
    "boot/vmlinuz-virt": KERNEL,
    "boot/initramfs-virt": INITRD,
    "live.iso": LIVE,
}
MIB = 1 << 20
LIMITS = {
    **{prefix + name: 64 * MIB for prefix, names in BUILDS.items() for name in names},
    **{name: 512 * MIB for name in ALPINE},
    "system.dsk": 64 << 30,
    "site.tar": 512 * MIB,
    "packages/active.json": 4096,
    "packages/base.tar": 384 * MIB,
    **{f"packages/{name}.tar": 300 * MIB for name in MANIFEST},
}
EXPANDED_PACKAGES = {
    "packages/libreoffice-writer.tar": 448 * MIB,
    "packages/gnome-2048.tar": 300 * MIB,
}
BASH = "packages/bash.tar"
HEX = r"[0-9a-f]{64}"


def _canonical(path):
    if not path.is_absolute() or path.resolve(strict=True) != path:
        raise ValueError("canonical absolute path required")


class InUse(ValueError):
    """A competing holder, distinct from invalid paths or permissions."""


@contextmanager
def _locked(*paths):
    with ExitStack() as stack:
        for path in paths:
            _canonical(path)
            if stack.enter_context(workspace.directory(path)) is None:
                raise InUse("workspace in use")
        yield


def _fresh(source, destination):
    parent = destination.parent
    _canonical(parent)
    info = parent.stat()
    # samefile also catches alternate casing of an APFS ancestor.
    if (
        info.st_uid != os.geteuid()
        or info.st_mode & 0o077
        or any(path.samefile(source) for path in destination.parents)
        or destination.name == ".."
    ):
        raise ValueError("choose a separate private destination")
    # Leave an interrupted attempt visibly incomplete. Never resume into
    # a directory that might already contain someone's working disk.
    destination.mkdir(mode=0o700)


def _file(path, limit):
    _canonical(path)
    info = path.lstat()
    if (
        not stat.S_ISREG(info.st_mode)
        or info.st_nlink != 1
        or info.st_uid != os.geteuid()
        or not 0 < info.st_size <= limit
    ):
        raise ValueError("expected an owned, bounded regular file")
    return info.st_size


def _read(path, limit):
    _file(path, limit)
    return catalog._read(path, limit)


# Darwin sys/fcntl.h. Also protect intermediate path components on
# Python builds which don't expose O_NOFOLLOW_ANY by name.
NO_LINKS = getattr(os, "O_NOFOLLOW_ANY", 0x20000000)


@contextmanager
def _payload(path, size, *, cargo_binary=False):
    if sys.platform != "darwin":
        raise ValueError("APFS cloning on macOS required")
    with os.fdopen(
        os.open(path, os.O_RDONLY | os.O_NONBLOCK | NO_LINKS), "rb"
    ) as stream:
        fd = stream.fileno()
        info = os.fstat(fd)
        if (
            not stat.S_ISREG(info.st_mode)
            or info.st_size != size
            # Cargo can hardlink release binaries to deps/. This exception
            # never applies to media, or even to the GUI snapshot.
            or (not cargo_binary and info.st_nlink != 1)
            or (cargo_binary and not info.st_mode & stat.S_IXUSR)
            or info.st_uid != os.geteuid()
        ):
            raise ValueError("input changed")
        # clonefile also copies resource forks and other metadata outside
        # the data fork digest. Leave OS provenance alone. Refuse all
        # other attributes, including quarantine, without stripping them.
        attrs = ctypes.CDLL(None, use_errno=True).flistxattr
        attrs.argtypes = [ctypes.c_int, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_int]
        attrs.restype = ctypes.c_ssize_t
        names = ctypes.create_string_buffer(4096)
        count = attrs(fd, names, len(names), 0)
        if count < 0 or names.raw[:count] not in (b"", b"com.apple.provenance\0"):
            raise ValueError("unexpected file metadata")
        yield stream


def _clone(source, target, size, *, cargo_binary=False):
    # fclonefileat is exclusive and has no cross-volume byte-copy fallback.
    # Verify the private snapshot, so a change to the original after cloning
    # cannot substitute bytes between verification and publication.
    with _payload(source, size, cargo_binary=cargo_binary) as stream:
        clone = ctypes.CDLL(None, use_errno=True).fclonefileat
        clone.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_char_p, ctypes.c_uint32]
        directory = os.open(target.parent, os.O_RDONLY | os.O_DIRECTORY | NO_LINKS)
        try:
            if clone(stream.fileno(), directory, os.fsencode(target.name), 0):
                error = ctypes.get_errno()
                raise OSError(error, os.strerror(error))
        finally:
            os.close(directory)
    with _payload(target, size) as stream:
        os.fchmod(stream.fileno(), 0o600)
        digest = hashlib.file_digest(stream, "sha256").hexdigest()
        if cargo_binary:
            # Catch ordinary builds and builds from another checkout on the
            # private copy. These markers cannot establish provenance.
            controller = Path(__file__).with_name("connection.py").resolve(strict=True)
            with mmap.mmap(stream.fileno(), size, access=mmap.ACCESS_READ) as image:
                if (
                    image.find(b"NS_UNCLASSIC_KIT") < 0
                    or image.find(os.fsencode(controller)) < 0
                ):
                    raise ValueError(
                        "build the GUI with unclassic-dev in this checkout"
                    )
            os.fchmod(stream.fileno(), 0o700)
        return digest


def stage_gui(source, destination):
    """Preserve a trusted Cargo release binary separately from the pinned media."""
    _canonical(source)
    size = source.stat().st_size
    if not 0 < size <= 256 * MIB:
        raise ValueError("unexpected GUI size")
    binary = destination / "SheepStation"
    _clone(source, binary, size, cargo_binary=True)


def _publish(path, data):
    # The completion record must appear whole and must not replace a file.
    with tempfile.NamedTemporaryFile(dir=path.parent) as staged:
        staged.write(data)
        staged.flush()
        os.fsync(staged.fileno())
        os.link(staged.name, path)


def _json(data):
    return json.dumps(data, sort_keys=True, separators=(",", ":")).encode()


def _active(root):
    raw = _read(root / "active.json", 4096)
    try:
        apps, base = featured.decode(raw)
    except (TypeError, KeyError) as exc:
        raise ValueError("invalid active package record") from exc
    # Match the canonical record written by featured.publish. No extra
    # fields may hitch a ride on a valid application digest.
    if set(apps) != set(featured.APPS) or raw != featured.encode(apps, base):
        raise ValueError("expected the two approved base applications")
    return base, hashlib.sha256(raw).hexdigest(), apps


def _inputs(kit, root, system_sha256, raw):
    if raw is None:
        raw = _read(kit / "kit.json", 8192)
    config = json.loads(raw)
    if not isinstance(config, dict):
        raise ValueError("invalid kit")
    for key in ("system", "site", "live", "boot"):
        if not isinstance(config.get(key), str):
            raise ValueError("invalid media path")
        path = Path(config[key])
        _canonical(path)
        if (
            path.is_relative_to(kit / "state")
            or path.name.casefold() == "workspace.dsk"
        ):
            raise ValueError("workspace media cannot be exported")
    workspace.prepared(kit, kit / "state", raw=raw)
    inputs = {
        "system.dsk": (Path(config["system"]), system_sha256),
        "site.tar": (Path(config["site"]), config["sha256"]),
        "live.iso": (Path(config["live"]), ALPINE["live.iso"]),
    }
    for name in ("vmlinuz-virt", "initramfs-virt"):
        inputs["boot/" + name] = (Path(config["boot"]) / name, ALPINE["boot/" + name])
    inputs.update(_launch_inputs(kit, root, _active(root)))
    return inputs


def _launch_inputs(kit, root, active, *, expanded_required=False):
    inputs = {}
    for prefix, names in BUILDS.items():
        pins = {}
        for line in _read(kit / prefix / "pins", 4096).decode("ascii").splitlines():
            pin, name = line.split()
            catalog._hex(pin, HEX)
            if name in pins:
                raise ValueError("ambiguous build pin")
            pins[name] = pin
        if "uc-mux" not in pins and "helper" in pins:
            raise ValueError(
                "legacy UnClassic helper kit is retired; rebuild and re-export with uc-mux (see docs/dev/UNCLASSIC-SETUP.md)"
            )
        for name in names:
            if name not in pins:
                raise ValueError("missing build pin")
            inputs[prefix + name] = (kit / prefix / name, pins[name])

    base, active_pin, _ = active
    inputs["packages/active.json"] = (root / "active.json", active_pin)
    inputs["packages/base.tar"] = (root / f"{base}.tar", base)
    for name in (*MANIFEST, "bash"):
        pointer = root / f"approved-{name}-{base}"
        if name == "bash" and not os.path.lexists(pointer):
            continue
        pin = _read(pointer, 64).decode("ascii")
        catalog._hex(pin, HEX)
        inputs[f"packages/{name}.tar"] = (root / f"trial-{name}-{pin}.tar", pin)
    expanded = {}
    for name in EXPANDED:
        pointer = root / f"approved-{name}-{base}"
        if not os.path.lexists(pointer):
            continue
        pin = _read(pointer, 64).decode("ascii")
        catalog._hex(pin, HEX)
        expanded[f"packages/{name}.tar"] = (root / f"trial-{name}-{pin}.tar", pin)
    if (expanded or expanded_required) and len(expanded) != len(EXPANDED):
        raise ValueError("incomplete expanded workspace packages")
    inputs.update(expanded)
    return inputs


def _limit(name):
    return EXPANDED_PACKAGES.get(name, LIMITS.get(name, 300 * MIB))


def check_installed(kit):
    """Check the installed inventory without hashing large files on every poll."""
    # Read only bounded pins and pointers. Launch still verifies actual
    # content under the package lock, independent of this readiness check.
    root = kit / "state/.uc-packages"
    active = _active(root)
    config = json.loads(_read(kit / "kit.json", 8192))
    expanded_required = isinstance(config, dict) and config.get("expanded") is True
    inputs = _launch_inputs(kit, root, active, expanded_required=expanded_required)
    for name, (path, _) in inputs.items():
        _file(path, _limit(name))
    return active


def next_featured(root: Path, active) -> int | None:
    """Read Software Center choices for check_installed's catalogue snapshot.

    None means the catalogue changed. Zero is a valid selection. Status
    reads run during a live session, so rely on the atomic selection
    record without taking a second exclusive package lock.
    """
    from store import Selection

    base, _, apps = active
    choice = Selection(root, apps, base).desired
    return int(choice) if _active(root) == active else None


def export(source: Path, destination: Path, system_sha256: str, *, raw=None) -> str:
    """Return the manifest SHA-256 to supply separately at install time."""
    catalog._hex(system_sha256, HEX)
    state = source / "state"
    root = state / ".uc-packages"
    with _locked(source, state, root):
        if os.path.lexists(root / "workspace.in-use"):
            raise ValueError("check the workspace before exporting")
        inputs = _inputs(source, root, system_sha256, raw)
        sizes = {
            name: _file(path, _limit(name))
            for name, (path, _) in inputs.items()
        }
        verify_wayvnc_repo(inputs["packages/base.tar"][0])
        # A misconfigured system path could point at a different person's
        # same-sized working disk. Reject before creating even a partial kit.
        with _payload(inputs["system.dsk"][0], sizes["system.dsk"]) as clean:
            if hashlib.file_digest(clean, "sha256").hexdigest() != system_sha256:
                raise ValueError("unexpected clean system disk")
        _fresh(source, destination)
        files = {}
        for name, (path, expected) in inputs.items():
            size = sizes[name]
            target = destination / name
            target.parent.mkdir(mode=0o700, exist_ok=True)
            pin = _clone(path, target, size)
            if pin != expected:
                raise ValueError("unapproved export input")
            files[name] = dict(size=size, sha256=pin)
        raw = _json(dict(version=1, files=files))
        _publish(destination / "manifest.json", raw)
        return hashlib.sha256(raw).hexdigest()


def _manifest(source, sha256):
    catalog._hex(sha256, HEX)
    raw = _read(source / "manifest.json", 16384)
    if hashlib.sha256(raw).hexdigest() != sha256:
        raise ValueError("unexpected setup manifest")
    data = json.loads(raw)
    # Require the canonical encoding to reject duplicate keys and versions
    # which compare equal to 1 in Python (true, 1.0).
    files = data.get("files") if isinstance(data, dict) else None
    if not isinstance(files, dict) or raw != _json(dict(version=1, files=files)):
        raise ValueError("invalid setup manifest")
    limits = LIMITS.copy()
    if BASH in files:
        limits[BASH] = 300 * MIB
    has_expanded = [name for name in EXPANDED_PACKAGES if name in files]
    if has_expanded:
        if len(has_expanded) != len(EXPANDED_PACKAGES):
            raise ValueError("incomplete expanded setup inventory")
        limits.update(EXPANDED_PACKAGES)
    if "helper" in files or "trials/library-helper" in files:
        raise ValueError(
            "legacy UnClassic helper kit is retired; rebuild and re-export with uc-mux (see docs/dev/UNCLASSIC-SETUP.md)"
        )
    if files.keys() != limits.keys():
        raise ValueError("unexpected setup inventory")
    for name, limit in limits.items():
        item = files[name]
        if (
            not isinstance(item, dict)
            or item.keys() != {"size", "sha256"}
            or type(item["size"]) is not int
            or _file(source / name, limit) != item["size"]
        ):
            raise ValueError("invalid setup file")
        catalog._hex(item["sha256"], HEX)
        if name in ALPINE and item["sha256"] != ALPINE[name]:
            raise ValueError("unexpected Alpine image")
    expected = {"manifest.json", *limits}
    for folder in ("build", "packages", "boot"):
        expected.add(folder)
        if set(os.listdir(source / folder)) != {
            Path(name).name for name in limits if Path(name).parent == Path(folder)
        }:
            raise ValueError("unexpected setup folder contents")
    if set(os.listdir(source)) != {name for name in expected if "/" not in name}:
        raise ValueError("unexpected setup contents")
    verify_wayvnc_repo(source / "packages/base.tar")
    return files


def probe(source: Path, sha256: str) -> bool:
    """Cheap status only. The installer must still verify every payload."""
    with _locked(source):
        _manifest(source, sha256)
    return True


def install(source: Path, destination: Path, sha256: str, *, companion=False) -> Path:
    """Install offline into a new private directory. Never register or launch."""
    with _locked(source):
        files = _manifest(source, sha256)
        # SheepStation supplies and exclusively owns its Mac. Never copy or
        # hash even the standalone installer’s clean Mac seed for a companion.
        if companion:
            del files["system.dsk"]
        # A partial destination blocks retries to protect an existing disk.
        # Reject bad media before reserving that path. Still verify each
        # private clone below in case an input changes after this check.
        for name, item in files.items():
            with _payload(source / name, item["size"]) as stream:
                if hashlib.file_digest(stream, "sha256").hexdigest() != item["sha256"]:
                    raise ValueError("setup content changed")
        if _active(source / "packages")[0] != files["packages/base.tar"]["sha256"]:
            raise ValueError("invalid package catalogue")
        _fresh(source, destination)
        state = destination / "state"
        root = state / ".uc-packages"
        for folder in ("build", "boot", "state", "state/.uc-packages"):
            (destination / folder).mkdir(mode=0o700)
        base = files["packages/base.tar"]["sha256"]
        with _locked(destination, state, root):
            for name, item in files.items():
                target = destination / name
                pin = item["sha256"]
                if name == "packages/base.tar":
                    target = root / f"{base}.tar"
                elif name == "packages/active.json":
                    target = root / "active.json"
                elif name.startswith("packages/"):
                    app = Path(name).stem
                    target = root / f"trial-{app}-{pin}.tar"
                    _publish(root / f"approved-{app}-{base}", pin.encode())
                if _clone(source / name, target, item["size"]) != pin:
                    raise ValueError("setup content changed")
            if _active(root)[0] != base:
                raise ValueError("invalid package catalogue")
            for prefix, names in BUILDS.items():
                pins = "".join(
                    f"{files[prefix + name]['sha256']}  {name}\n" for name in names
                )
                _publish(destination / prefix / "pins", pins.encode())
            if companion:
                _publish(destination / "runtime.sha256", sha256.encode("ascii"))
                return destination
            system = destination / "system.dsk"
            if os.path.lexists(root / "workspace.dsk"):
                raise ValueError("workspace disk already present")
            try:
                workspace.system_copy(root, system)
            except subprocess.CalledProcessError as exc:
                raise ValueError("could not create workspace disk") from exc
            config = dict(
                documents=True,
                boot=str(destination / "boot"),
                system=str(system),
                live=str(destination / "live.iso"),
                site=str(destination / "site.tar"),
                sha256=files["site.tar"]["sha256"],
            )
            if all(name in files for name in EXPANDED_PACKAGES):
                config["expanded"] = True
            raw = _json(config)
            if len(raw) > 8192:
                raise ValueError("workspace paths too long")
            workspace.prepared(destination, state, raw=raw)
            _publish(destination / "kit.json", raw)
    return destination


if __name__ == "__main__":
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    action = parser.add_subparsers(dest="action", required=True)
    for command in ("export", "install"):
        sub = action.add_parser(command)
        sub.add_argument("--source", type=Path, required=True)
        sub.add_argument("--destination", type=Path, required=True)
        if command == "install":
            sub.add_argument("--sha256", required=True)
        else:
            sub.add_argument("--system-sha256", required=True)
    args = vars(parser.parse_args())
    try:
        print((export if args.pop("action") == "export" else install)(**args))
    except (OSError, ValueError) as exc:
        parser.error(str(exc))
