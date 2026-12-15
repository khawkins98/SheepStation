"""Host-only approval of disposable app sessions against a pinned parent index."""

import argparse
from dataclasses import dataclass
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
from mousepad.profiles import ALL_MANAGED, EXPANDED, EXPANDED_PROFILES, MANIFEST, PROFILES, managed_executable


def program(name):
    # Bash is an optional dependency of the native terminal. It never
    # becomes a Finder trial or a selectable desktop executable.
    return "/bin/bash" if name == "bash" else managed_executable(name)


def commands(name):
    # Only the host's static, independently reviewed short names can ever
    # reach the Alpine installer. The Classic client has no install command.
    if name not in (*PROFILES, *EXPANDED_PROFILES, "bash") or not re.fullmatch(
        r"[a-z][a-z0-9-]{0,30}", name
    ):
        raise ValueError("unsupported application")
    packages = (
        "bash"
        if name == "bash"
        else " ".join(
            (
                "sway",
                "grim",
                "dbus",
                "font-dejavu",
                "xkeyboard-config",
                name,
                *ALL_MANAGED[name].dependencies,
            )
        )
    )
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
            boot=args.boot,
            live=args.live,
            browser=False,
            applications=False,
            trial=name if name == "libreoffice-writer" else None,
        )
        plan = stage.select_packages(
            work,
            stage.session(vm, disk, resolve, cancel),
            writer=name == "libreoffice-writer",
        )
        fill(work, base, plan, cancel)
        candidate = work / "trial.tar"
        stage.archive(work, [*stage.INDEXES, *plan], candidate)
        reply = stage.session(vm, candidate, verify, cancel)
        validate(name, plan, reply)
        if cancel.signum:
            raise SystemExit(128 + cancel.signum)
        pin = shared.digest(candidate)
        if name in MANIFEST:
            from mousepad.desktop import discover

            discover(candidate, pin, name)
        elif name in EXPANDED:
            from icons.experiment import artwork
            from icons.resources import suite

            suite(artwork(name))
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
    provider = ALL_MANAGED[name].provider if name in ALL_MANAGED else None
    if provider:
        owner_versions = [
            Path(path).name[:-4]
            for path in plan
            if re.fullmatch(
                rf"(?:main|community)/aarch64/{provider}-[0-9][A-Za-z0-9._+~-]*-r[0-9]+\.apk",
                path,
            )
        ]
    else:
        owner_versions = versions
    if (
        len(versions) != 1
        or len(owner_versions) != 1
        or reply.splitlines().count(
            f"{program(name)} is owned by {owner_versions[0]}".encode()
        )
        != 1
    ):
        raise ValueError("unverified executable owner")


def approval(root, digest, name):
    if name not in (*PROFILES, *EXPANDED_PROFILES, "bash"):
        raise ValueError("unsupported approval")
    try:
        pin = catalog._read(root / f"approved-{name}-{digest}", 64).decode("ascii")
    except FileNotFoundError:
        return None
    if not re.fullmatch("[a-f0-9]{64}", pin):
        raise ValueError("bad trial approval")
    archive = root / f"trial-{name}-{pin}.tar"
    limit = (448 if name == "libreoffice-writer" else 300) * 1024 * 1024
    if (
        not archive.is_file()
        or archive.is_symlink()
        or archive.stat().st_size > limit
        or shared.digest(archive) != pin
    ):
        raise ValueError("unapproved trial archive")
    return archive, pin


def approved(root, digest):
    return {name: item for name in PROFILES if (item := approval(root, digest, name))}


def approved_expanded(root, digest):
    return {
        name: item
        for name in EXPANDED_PROFILES
        if (item := approval(root, digest, name))
    }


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


def cache_install(args, root, digest, cancel, name):
    from prepared import cache

    if name not in MANIFEST:
        raise ValueError("unapproved installation")
    item = approval(root, digest, name)
    if item is None:
        raise ValueError(f"prepare {name} first")
    archive, source = item
    with tempfile.TemporaryDirectory(dir=root) as tmp:
        candidate = Path(tmp) / "candidate"
        pin = cache.build(args, cancel, archive, source, candidate, app=name)
        os.replace(candidate, root / f"{name}-{pin}.raw")
        catalog._replace(layer_pointer(root, name, source), pin.encode(), 0o600)


def layer_pointer(root, app, source):
    # Only AbiWord had a v1 receipt. Bind all later approvals to both
    # the application and its full signed repository, including dependencies.
    key = "layer-v1-" if app == "abiword" else f"layer-v2-{app}-"
    return root / (key + source)


def prepared_image(root, app, source):
    if app not in MANIFEST:
        return None
    try:
        pin = catalog._read(layer_pointer(root, app, source), 64).decode("ascii")
    except FileNotFoundError:
        return None
    if not re.fullmatch("[0-9a-f]{64}", pin):
        raise ValueError("invalid prepared installation")
    return root / f"{app}-{pin}.raw", pin


def discoveries(archives):
    from mousepad.desktop import discover

    # A dependency may have a desktop entry of its own. Only the reviewed
    # application named by each approval can acquire a Finder shortcut.
    return {name: discover(path, pin, name) for name, (path, pin) in archives.items()}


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


@dataclass(frozen=True)
class SessionPlan:
    """The host picks capabilities before either provider can open a port."""

    slots: str
    trial: str | None
    workspace: bool

    def __post_init__(self):
        if self.trial is None:
            if self.slots not in ("T", "WT", "CT", "WCT"):
                raise ValueError("invalid shared library session")
        elif self.slots != "W" or self.trial not in MANIFEST:
            raise ValueError("invalid isolated session")

    @property
    def channels(self):
        return self.slots + ("D" if self.workspace else "")


def launch(args, root, digest, cancel, *, owner=None):
    archives = approved(root, digest)
    found = discoveries(archives)
    desktop = getattr(args, "documents", False)
    expanded = getattr(args, "expanded", False)
    if expanded and not desktop:
        raise ValueError("--expanded requires --documents")
    if owner is not None and (not desktop or args.action != "companion"):
        raise ValueError("companion requires a complete shared desktop")
    if desktop and set(found) != set(MANIFEST):
        raise ValueError("prepare every approved document application first")
    extra = approved_expanded(root, digest) if expanded else {}
    if expanded and set(extra) != set(EXPANDED):
        raise ValueError("prepare every approved expanded application first")
    # A separately requested desktop must neither depend on nor consume
    # a legacy trial scheduled for a future isolated session.
    queue = None if desktop else Queue(root, digest, archives)
    if queue is not None and queue.current != b"F":
        raise NotImplementedError(
            "isolated M0 trial launcher retired in Milestone 1; run cancel-trial or launch --documents workspace"
        )
    # The GUI may have waited for a lease. Recheck the registered disk
    # under the library lock before continuing.
    disk = None
    if args.action == "workspace":
        from workspace import disk_identity, system_copy

        expected = getattr(args, "workspace_id", None)
        if expected is None:
            disk = system_copy(root, args.system)
        else:
            disk = root / "workspace.dsk"
            if disk_identity(disk, args.system) != expected:
                raise ValueError("registered workspace disk changed")
    trial = queue.take() if queue else None
    plan = SessionPlan(
        args.center.slots,
        trial[0] if trial else None,
        args.action == "workspace",
    )
    # Keep persistent boot media separate from the disposable library.
    # No Linux process receives the disk or a host filesystem path.
    options = vars(args).copy()
    if plan.workspace:
        options["workspace_disk"] = disk
    options.update(
        volumes=plan.workspace or owner is not None,
        shell_archive=approval(root, digest, "bash"),
        editors={**archives, **extra} if desktop else None,
    )
    args.center.queue = queue
    available = frozenset(found) | (frozenset(extra) if expanded else frozenset())
    args.center.library = library_index.resources(*args.repo, available)
    return shared.launch(argparse.Namespace(**options), cancel, plan.slots, owner=owner)
