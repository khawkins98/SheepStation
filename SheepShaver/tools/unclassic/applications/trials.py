"""Host-only approval of disposable app sessions against a pinned parent index."""

import argparse
import os
from pathlib import Path
import re
import shutil
import tarfile
import tempfile
from concurrent.futures import ThreadPoolExecutor

import catalog
import library_index
import shared
from alpine import stage
from mousepad.profiles import PROFILES, executable


def program(name):
    # Bash is an optional dependency of the native terminal. It never
    # becomes a Finder trial or a selectable desktop executable.
    return "/bin/bash" if name == "bash" else executable(name)


def commands(name):
    # Only the host's static, independently reviewed short names can ever
    # reach the Alpine installer. The Classic client has no install command.
    if name not in (*PROFILES, "bash") or not re.fullmatch(
        r"[a-z][a-z0-9-]{0,30}", name
    ):
        raise ValueError("unsupported application")
    packages = "sway grim dbus font-dejavu xkeyboard-config " + name
    # Ristretto opens its main window without a thumbnailer, but a first
    # image then blocks behind an XFCE service warning.
    if name == "ristretto":
        packages += " tumbler"
    if name == "bash":
        packages = "bash"
    start = f"{stage.UNPACK} && {stage.APK} add"
    binary = program(name)
    return (
        f"{start} --simulate {packages}",
        f"{start} {packages} && apk verify /repo/*/aarch64/*.apk && "
        f"test -x {binary} && apk info --who-owns {binary}",
    )


def fill(root, base, plan, cancel):
    # Reuse only exact members in the signed resolver plan. Reverify every
    # signature in a fresh VM, including cache hits, before publication.
    missing = dict(plan)
    with tarfile.open(base, "r:") as archive:
        for member in archive:
            if member.name not in missing:
                continue
            if not member.isfile() or missing.pop(member.name) != member.size:
                raise ValueError("unexpected cached package")
            path = root / member.name
            with archive.extractfile(member) as src, path.open("xb") as dst:
                shutil.copyfileobj(src, dst)

    def download(name):
        if cancel.signum:
            raise SystemExit(128 + cancel.signum)
        stage.fetch(root, name, missing[name])
        if (root / name).stat().st_size != missing[name]:
            raise ValueError("incomplete download")

    print(
        f"Reusing {len(plan) - len(missing)}, fetching {len(missing)} packages",
        flush=True,
    )
    with ThreadPoolExecutor(max_workers=4) as pool:
        list(pool.map(download, missing))


def prepare(args, root, digest, name, cancel):
    resolve, verify = commands(name)
    base = root / (digest + ".tar")
    indexes = library_index._indexes(base, digest)
    with tempfile.TemporaryDirectory(dir=root) as tmp:
        work = Path(tmp)
        for key, data in indexes.items():
            dest = work / key
            dest.parent.mkdir(parents=True)
            dest.write_bytes(data)
        disk = work / "indexes.tar"
        stage.archive(work, stage.INDEXES, disk)
        vm = argparse.Namespace(
            boot=args.boot, live=args.live, browser=False, applications=False
        )
        plan = stage.select_packages(work, stage.session(vm, disk, resolve, cancel))
        fill(work, base, plan, cancel)
        candidate = work / "trial.tar"
        stage.archive(work, [*stage.INDEXES, *plan], candidate)
        reply = stage.session(vm, candidate, verify, cancel)
        validate(name, plan, reply)
        if cancel.signum:
            raise SystemExit(128 + cancel.signum)
        pin = shared.digest(candidate)
        candidate.chmod(0o400)
        with candidate.open("rb") as stream:
            os.fsync(stream.fileno())
        os.replace(candidate, root / f"trial-{name}-{pin}.tar")
        catalog._replace(root / f"approved-{name}-{digest}", pin.encode(), 0o600)
        print("Verified", name, len(plan), pin, flush=True)


def validate(name, plan, reply):
    verified = re.findall(rb"^/repo/(\S+\.apk): OK$", reply, re.MULTILINE)
    if sorted(verified) != sorted(path.encode("ascii") for path in plan):
        raise ValueError("incomplete APK signature verification")
    versions = [
        Path(path).name[:-4]
        for path in plan
        if re.fullmatch(
            rf"(?:main|community)/aarch64/{name}-[0-9][A-Za-z0-9._+~-]*-r[0-9]+\.apk",
            path,
        )
    ]
    if (
        len(versions) != 1
        or reply.splitlines().count(
            f"{program(name)} is owned by {versions[0]}".encode()
        )
        != 1
    ):
        raise ValueError("unverified executable owner")


def approval(root, digest, name):
    if name not in (*PROFILES, "bash"):
        raise ValueError("unsupported approval")
    try:
        pin = catalog._read(root / f"approved-{name}-{digest}", 64).decode("ascii")
    except FileNotFoundError:
        return None
    if not re.fullmatch("[a-f0-9]{64}", pin):
        raise ValueError("bad trial approval")
    archive = root / f"trial-{name}-{pin}.tar"
    if not archive.is_file() or archive.is_symlink() or shared.digest(archive) != pin:
        raise ValueError("unapproved trial archive")
    return archive, pin


def approved(root, digest):
    return {name: item for name in PROFILES if (item := approval(root, digest, name))}


class Queue:
    """One bounded next-boot choice per host-approved snapshot."""

    def __init__(self, root, digest, archives):
        self.path = root / ("next-" + digest)
        # A..E are the only trial selectors in this wire version. F and G
        # are cancel and status even when a new app becomes available.
        ids = tuple(library_index.OPTIONAL.values())
        if len(set(ids)) != len(ids) or not set(ids) <= set(range(3, 8)):
            raise ValueError("incompatible trial selectors")
        self.choices = {
            bytes([65 + library_index.OPTIONAL[name] - 3]): (name, *archive)
            for name, archive in archives.items()
        }
        try:
            self.current = catalog._read(self.path, 65)
        except FileNotFoundError:
            self.current = b"F"
        # Bind the pending action to the original archive. A new approval
        # must not silently change which software a prior request launches.
        if self.current != b"F":
            item = self.choices.get(self.current[:1])
            if not item or self.current[1:] != item[2].encode():
                raise ValueError("stale trial selection, use cancel-trial")
        self.changes = 0

    def request(self, data):
        if data == b"G":
            return self.current[:1] * 2
        if data == b"F":
            value = data
        elif data in self.choices:
            value = data + self.choices[data][2].encode()
            if self.current not in (b"F", value):
                raise ValueError("cancel the pending trial first")
        else:
            raise ValueError("trial not approved")
        if value != self.current:
            if self.changes >= 32:
                raise ValueError("trial selection limit")
            self.changes += 1
            catalog._replace(self.path, value, 0o600)
            self.current = value
        return data * 2

    def take(self):
        if self.current == b"F":
            return None
        choice = self.choices[self.current[:1]]
        # Consume before running untrusted software, even on a failed boot.
        self.request(b"F")
        return choice


def cache_abiword(args, root, digest, cancel):
    from prepared import cache

    item = approved(root, digest).get("abiword")
    if item is None:
        raise ValueError("prepare abiword first")
    archive, source = item
    with tempfile.TemporaryDirectory(dir=root) as tmp:
        candidate = Path(tmp) / "candidate"
        pin = cache.build(args, cancel, archive, source, candidate)
        os.replace(candidate, root / f"abiword-{pin}.raw")
        catalog._replace(root / ("layer-v1-" + source), pin.encode(), 0o600)


def prepared_image(root, app, source):
    if app != "abiword":
        return None
    try:
        pin = catalog._read(root / ("layer-v1-" + source), 64).decode("ascii")
    except FileNotFoundError:
        return None
    if not re.fullmatch("[0-9a-f]{64}", pin):
        raise ValueError("invalid prepared installation")
    return root / f"abiword-{pin}.raw", pin


def launch(args, root, digest, cancel):
    from mousepad import launch as editor

    archives = approved(root, digest)
    queue = Queue(root, digest, archives)
    trial = queue.take()
    if trial:
        args.app, archive, pin = trial
        args.repo = (archive, pin)
        args.prepared = prepared_image(root, args.app, pin)
        args.build = args.build / "trials"
        print(
            f"Isolated trial. Open Gallery > Linux Applications > {PROFILES[args.app]}",
            flush=True,
        )
        with tempfile.TemporaryDirectory(dir="/tmp", prefix="uc-trial-") as tmp:
            return editor.serve(Path(tmp), args, cancel)
    args.shell_archive = approval(root, digest, "bash")
    args.center.queue = queue
    args.center.library = library_index.resources(*args.repo, frozenset(archives))
    return shared.launch(args, cancel, args.center.slots)
