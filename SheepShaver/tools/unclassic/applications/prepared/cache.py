"""Offline single-application installation cache for pinned ARM64 Alpine 3.25.

Pass --boot and --live as in applications/packages.py. For a first build,
pass --app with the profile key (default abiword), --repo with the
host-prepared application archive, --sha256 with its
previously approved pin, and --out with a new private path outside git.
The builder writes the installed files to a separate disk. Two fresh VMs
exercise it read-only before publication. Retain the printed UC-LAYER pin.

On subsequent runs keep --app, use --reuse with that output and --sha256 with the
UC-LAYER pin. No package repository is attached. All user changes stay
in guest RAM. Never use an untrusted pin or change inputs while running.
The layer is executable guest code and may contain privileged binaries.
Only the pinned executable builds and package counts below are supported.

This standalone experiment does not launch a Mac, persist user documents
or change Software Center. Keep all generated images outside the repository.
"""

import argparse
import hashlib
import io
import os
from pathlib import Path
from typing import NamedTuple
import re
import select
import subprocess as sp
import sys
import tarfile
import tempfile
import time

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1]))
import run  # noqa: E402 - sibling tool owns admission and the pinned boot recipe

sys.path.insert(0, str(HERE.parent))
from mousepad.profiles import PROFILES, executable  # noqa: E402

SIZE = 512 << 20


class Snapshot(NamedTuple):
    version: str
    count: int
    sha256: str


# An approved launch profile is insufficient to cache privileged files.
# Require a reviewed APK inventory size and exact installed executable at
# build time and on each cold restore. The archive pin binds dependencies.
SNAPSHOTS = {
    "abiword": Snapshot(
        "3.0.8-r0",
        121,
        "86a0701cdea33abea8b4f4f854b33efa5461ce860bc03430c36b0120605bf63e",
    ),
    "gnumeric": Snapshot(
        "1.12.60-r1",
        129,
        "b33057cacf000061b856692ca4ee818a16cfde705c54e1a9e431a0bff3ee54e6",
    ),
    "mousepad": Snapshot(
        "0.7.0-r0",
        132,
        "9593eaad97e91d8a5721469ba707f151ab2e962e47e263f3cd847922f7db13e9",
    ),
    "ristretto": Snapshot(
        "0.14.0-r0",
        248,
        "9fedfcd5e042a881a4e17cf1928d80dd29c3b6cf51b49a05712ed7262bef5d7a",
    ),
}


def layer_size(app):
    if app not in PROFILES or app not in SNAPSHOTS:
        raise ValueError("unapproved installation profile")
    # Tumbler and its codecs bring the Ristretto file payload over 512 MiB.
    # Preserve the existing AbiWord layer size and format.
    return (768 << 20) if app == "ristretto" else SIZE


def dependencies(app):
    return ("tumbler",) if app == "ristretto" else ()


def add_profile(tar, app):
    layer_size(app)
    snapshot = SNAPSHOTS[app]
    # The bootstrap reads fields as data, never shell source. Both the
    # product and the cold-restore probe receive the same trusted record.
    fields = (
        app,
        executable(app),
        f"{app}-{snapshot.version}",
        str(snapshot.count),
        snapshot.sha256,
        *dependencies(app),
    )
    data = (" ".join(fields) + "\n").encode("ascii")
    item = tarfile.TarInfo("layer-profile")
    item.mode = 0o444
    item.size = len(data)
    tar.addfile(item, io.BytesIO(data))


def evidence(reply, building, app="abiword"):
    # The terminal is silent during script transfer. No echoed command or
    # success-only sentinel may stand in for a live compositor observation.
    def one(pattern):
        found = re.findall(pattern, reply, re.M)
        if len(found) != 1:
            raise RuntimeError("missing or duplicate guest evidence")
        return found[0]

    if not reply.endswith(b"UC-STATUS-0-END\n") or b"ERROR:" in reply:
        raise RuntimeError("guest transaction failed")
    path = re.escape(executable(app).encode("ascii"))
    if one(rb"^([a-f0-9]{64})  " + path + rb"$") != SNAPSHOTS[app].sha256.encode():
        raise RuntimeError("unexpected executable build")
    boot_id = one(rb"^UC-BOOT ([a-f0-9]{64})$")
    if building:
        one(rb"^UC-PREPARED [1-9][0-9]*$")
    else:
        one(rb"^UC-RESTORED$")
        one(rb"^UC-MAPPED [1-9][0-9]* [1-9][0-9]*$")
    return boot_id


def digest(path):
    with path.open("rb") as src:
        return hashlib.file_digest(src, "sha256").hexdigest()


def boot(args, cancel, source, output=None, *, app="abiword"):
    if cancel.signum:
        raise SystemExit(128 + cancel.signum)
    with tempfile.TemporaryDirectory(dir="/tmp", prefix="uc-layer-") as tmp:
        work = Path(tmp)
        cmd = run.linux_args(args.boot, work, True, args.live)
        cmd[cmd.index("-m") + 1] = "4096M"
        script = "prepare.sh" if output else "reuse.sh"
        helpers = work / "helper.tar"
        with tarfile.open(helpers, "x", format=tarfile.USTAR_FORMAT) as tar:
            add_profile(tar, app)
            for path in [
                HERE / script,
                HERE / "restore.sh",
                HERE / "window.sh",
                HERE.parent / "mousepad/sway.conf",
            ]:
                with path.open("rb") as src:
                    item = tarfile.TarInfo(path.name)
                    item.size = os.fstat(src.fileno()).st_size
                    item.mode = 0o644
                    tar.addfile(item, src)
        for label, path in [("source", source), ("helpers", helpers), ("out", output)]:
            if path is None:
                continue
            link = work / label
            link.symlink_to(path.resolve(strict=True))
            writable = "" if label == "out" else ",readonly=on"
            cmd += [
                "-drive",
                f"file={link},format=raw,if=none,id={label}{writable}",
                "-device",
                f"virtio-blk-pci,drive={label}",
            ]
        with sp.Popen(
            cmd, stdin=sp.PIPE, stdout=sp.PIPE, bufsize=0, start_new_session=True
        ) as vm:

            def until(marker):
                deadline = time.monotonic() + 70
                data = bytearray()
                while marker not in data:
                    if cancel.signum:
                        raise SystemExit(128 + cancel.signum)
                    if len(data) > 1 << 20 or time.monotonic() > deadline:
                        raise TimeoutError("unexpected Linux startup")
                    if select.select([vm.stdout], [], [], 0.25)[0]:
                        chunk = vm.stdout.read(4096)
                        if not chunk:
                            raise RuntimeError("Linux stopped")
                        data.extend(chunk)
                return bytes(data).replace(b"\r", b"")

            try:
                until(b"localhost login: ")
                vm.stdin.write(b"root\r")
                until(b"localhost:~# ")
                vm.stdin.write(b"stty -echo && PS1=''; echo UC-READY-$?\r")
                until(b"\nUC-READY-0\r\n")
                command = (
                    "set -- $(sha256sum /proc/sys/kernel/random/boot_id); echo UC-BOOT $1; "
                    f"cd /tmp && tar xf /dev/vdc && sh {script}; echo UC-STATUS-$?-END\r"
                )
                vm.stdin.write(command.encode())
                reply = until(b"-END\r\n")
                identity = evidence(reply, bool(output), app)
                for line in reply.splitlines():
                    if line.startswith(b"UC-"):
                        print(line.decode("ascii"), flush=True)
                return identity
            finally:
                run.stop_linux(vm)


def check_layer(args, cancel, layer, pin, seen, *, app="abiword"):
    if (
        layer.is_symlink()
        or not layer.is_file()
        or layer.stat().st_size != layer_size(app)
        or digest(layer) != pin
    ):
        raise ValueError("unapproved layer")
    identity = boot(args, cancel, layer, app=app)
    if identity in seen or digest(layer) != pin:
        raise RuntimeError("repeated boot identity or modified layer")
    seen.add(identity)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ["boot", "live"]:
        parser.add_argument("--" + name, required=True, type=Path)
    parser.add_argument("--app", choices=SNAPSHOTS, default="abiword")
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--repo", type=Path, help="approved trial APK archive")
    source.add_argument("--reuse", type=Path, help="previously prepared private layer")
    parser.add_argument("--out", type=Path, help="new layer destination for --repo")
    parser.add_argument(
        "--sha256", required=True, help="trusted pin of --repo or --reuse"
    )
    args = parser.parse_args()
    if bool(args.repo) != bool(args.out):
        parser.error("--out is required only with --repo")
    os.umask(0o077)
    cancel = run.admission()
    if args.reuse:
        check_layer(args, cancel, args.reuse, args.sha256, set(), app=args.app)
        return
    build(args, cancel, args.repo, args.sha256, args.out, app=args.app)


def build(args, cancel, repo, expected, out, *, app="abiword"):
    size = layer_size(app)
    if out.exists() or out.is_symlink() or digest(repo) != expected:
        raise ValueError("check repository pin and choose fresh output")
    with tempfile.TemporaryDirectory(dir=out.parent) as tmp:
        layer = Path(tmp) / "layer"
        with layer.open("xb") as f:
            f.truncate(size)
        seen = {boot(args, cancel, repo, layer, app=app)}
        layer.chmod(0o400)
        with layer.open("rb") as f:
            os.fsync(f.fileno())
        pin = digest(layer)
        for _ in range(2):
            check_layer(args, cancel, layer, pin, seen, app=app)
        if cancel.signum:
            raise SystemExit(128 + cancel.signum)
        os.link(layer, out)
        print("UC-LAYER", pin)
        return pin


if __name__ == "__main__":
    main()
