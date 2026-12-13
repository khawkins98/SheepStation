"""Private host catalogue for a single curated Linux ARM64 editor.

The trusted host chooses a build and supplies its pin. The Classic client can
present a launch reference only. Nothing here executes the supplied bytes.
"""

import argparse
import fcntl
import hashlib
import json
import os
import re
import secrets
import stat
import tempfile
from contextlib import contextmanager
from pathlib import Path

_APP = "linux.editor"
_MAX_BINARY = 64 * 1024 * 1024


def _version(number):
    if type(number) is not int or number not in (1, 2):
        raise ValueError("unsupported editor release")


def _hex(value, pattern):
    if type(value) is not str or not re.fullmatch(pattern, value):
        raise ValueError("invalid editor reference or SHA-256 digest")


@contextmanager
def _locked(root, *, write=False, packages=False):
    # The caller owns the trusted parent directory. Do not rely on the
    # caller's umask, cwd or document name choices for catalogue state.
    root = Path(root).absolute()
    root.mkdir(mode=0o700, parents=True, exist_ok=True)
    folder = root / (".uc-packages" if packages else ".uc-editor-catalog")
    folder.mkdir(mode=0o700, exist_ok=True)
    fd = os.open(folder, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        info = os.fstat(fd)
        if info.st_uid != os.geteuid() or info.st_mode & 0o077:
            raise ValueError("catalogue must be private")
        mode = fcntl.LOCK_EX if write else fcntl.LOCK_SH
        try:
            fcntl.flock(fd, mode | (fcntl.LOCK_NB if packages else 0))
        except BlockingIOError:
            raise SystemExit("Package library in use. Close the session first.")
        yield folder
    finally:
        os.close(fd)


def _read(path, limit):
    flags = os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK
    with os.fdopen(os.open(path, flags), "rb") as stream:
        info = os.fstat(stream.fileno())
        if not stat.S_ISREG(info.st_mode) or info.st_size > limit:
            raise ValueError("expected a bounded regular file")
        data = stream.read(limit + 1)
    if len(data) != info.st_size:
        raise ValueError("catalogue input changed during read")
    return data


def _binary(path, digest):
    _hex(digest, r"[a-f0-9]{64}")
    data = _read(path, _MAX_BINARY)
    if hashlib.sha256(data).hexdigest() != digest:
        raise ValueError("editor SHA-256 mismatch")
    # Catch accidental host builds. This sanity check cannot authenticate
    # a release or ensure that its interpreter and libraries are present.
    if (
        len(data) < 64
        or data[:7] != b"\x7fELF\x02\x01\x01"
        or data[16:18] not in (b"\x02\0", b"\x03\0")
        or data[18:20] != b"\xb7\0"
    ):
        raise ValueError("expected a little-endian AArch64 ELF executable")
    return data


def _replace(path, data, mode):
    # A kill before replacing the pointer can strand a staged blob, never a
    # partial executable under the currently approved record.
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as out:
        tmp = Path(out.name)
        try:
            out.write(data)
            out.flush()
            os.fchmod(out.fileno(), mode)
            os.fsync(out.fileno())
            out.close()
            os.replace(tmp, path)
        finally:
            tmp.unlink(missing_ok=True)
    try:
        directory = os.open(path.parent, os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.fsync(directory)
        finally:
            os.close(directory)
    except OSError as exc:
        # The pointer is visible at this point. Never suggest the previous
        # approval is still in effect if its directory sync alone failed.
        if path.name == "active.json":
            raise PublishedError(
                "catalogue published, durability uncertain. "
                "Recheck current before continuing"
            ) from exc
        raise


class PublishedError(OSError):
    """The selected state changed, but its final directory sync failed."""


def _publish(folder, record):
    state = {"app": _APP, "release": record}
    _replace(folder / "active.json", json.dumps(state, sort_keys=True).encode(), 0o600)


def _load(folder):
    try:
        raw = _read(folder / "active.json", 2048)
    except FileNotFoundError:
        return None
    state = json.loads(raw)
    if (
        type(state) is not dict
        or set(state) != {"app", "release"}
        or state["app"] != _APP
    ):
        raise ValueError("unexpected catalogue identity")
    record = state["release"]
    if record is None:
        return None
    if (
        type(record) is not dict
        or set(record) != {"token", "version", "visible", "digest"}
        or type(record["visible"]) is not bool
    ):
        raise ValueError("invalid catalogue shape")
    _version(record["version"])
    _hex(record["token"], r"[A-F0-9]{16}")
    _hex(record["digest"], r"[a-f0-9]{64}")
    return record


def _path(folder, record):
    # No path field in the manifest or guest data may choose a host file.
    return folder / (record["token"] + "-" + record["digest"] + ".elf")


def _verified(folder, record):
    path = _path(folder, record)
    _binary(path, record["digest"])
    return dict(record, binary=str(path))


def _discard(folder, previous):
    # Publication already succeeded. An interrupted or failed cleanup can
    # leave unreferenced bytes. The pointer alone determines launchability.
    try:
        _path(folder, previous).unlink(missing_ok=True)
    except OSError:
        pass


def install(root, version, binary, digest):
    """Trusted staging only. Exact reinstall is idempotent and preserves pins."""
    _version(version)
    _hex(digest, r"[a-fA-F0-9]{64}")
    digest = digest.lower()
    data = _binary(binary, digest)
    with _locked(root, write=True) as folder:
        old = _load(folder)
        if old is not None:
            if old["version"] > version:
                raise ValueError("in-place downgrade refused")
            if old["version"] == version and old["digest"] != digest:
                raise ValueError("release already pinned to another build")
            if old["version"] != version and old["digest"] == digest:
                raise ValueError("new release requires a distinct build")
        record = dict(
            version=version,
            digest=digest,
            token=old["token"] if old else secrets.token_hex(8).upper(),
            visible=old["visible"] if old else True,
        )
        _replace(_path(folder, record), data, 0o500)
        approved = _verified(folder, record)
        _publish(folder, record)
        if old and old["digest"] != digest:
            _discard(folder, old)
        return approved


def current(root):
    """Return a verified snapshot for the next Gallery, or None."""
    with _locked(root) as folder:
        record = _load(folder)
        return _verified(folder, record) if record is not None else None


@contextmanager
def pin(root, token):
    """Prevent replacement while copying the selected release to guest media."""
    _hex(token, r"[A-F0-9]{16}")
    with _locked(root) as folder:
        record = _load(folder)
        if record is None or record["token"] != token:
            raise ValueError("stale editor shortcut")
        yield _verified(folder, record)


def resolve(root, token):
    """A hidden app remains launchable by an existing, valid shortcut."""
    with pin(root, token) as approved:
        return approved


def visible(root, value):
    if type(value) is not bool:
        raise ValueError("expected a boolean")
    with _locked(root, write=True) as folder:
        record = _load(folder)
        if record is None:
            raise ValueError("editor is absent")
        record["visible"] = value
        approved = _verified(folder, record)
        _publish(folder, record)
        return approved


def uninstall(root):
    """Revoke before cleanup. Documents live outside this private namespace."""
    with _locked(root, write=True) as folder:
        record = _load(folder)
        if record is not None:
            _publish(folder, None)
            _discard(folder, record)


def _main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("root", type=Path)
    sub = parser.add_subparsers(dest="action", required=True)
    for action in ("current", "show", "hide", "uninstall"):
        sub.add_parser(action)
    sub.add_parser("resolve").add_argument("token")
    stage = sub.add_parser("install")
    stage.add_argument("version", type=int, choices=(1, 2))
    stage.add_argument("binary", type=Path)
    stage.add_argument("sha256")
    args = parser.parse_args()
    root = args.root
    try:
        if args.action == "install":
            result = install(root, args.version, args.binary, args.sha256)
        elif args.action == "uninstall":
            result = uninstall(root)
        elif args.action == "current":
            result = current(root)
        elif args.action == "resolve":
            result = resolve(root, args.token)
        else:
            result = visible(root, args.action == "show")
    except (ValueError, OSError) as exc:
        parser.error(str(exc))
    print(json.dumps(result, sort_keys=True))


if __name__ == "__main__":
    _main()
