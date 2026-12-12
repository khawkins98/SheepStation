"""Build an offline Wayland repository using two disposable Alpine 3.25 boots.

Run with Python 3.11+ on Apple silicon. Supply the same --boot and --live as
../run.py, plus --out NEW_REPO_TAR. The Mac only downloads signed metadata
and packages. Alpine resolves, verifies and installs entirely in guest RAM.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import gzip
import hashlib
import os
from pathlib import Path
import re
import select
import signal
import subprocess as sp
import sys
import tarfile
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import run

MIRROR = "https://dl-cdn.alpinelinux.org/alpine/v3.25/"
INDEXES = ("main/aarch64/APKINDEX.tar.gz", "community/aarch64/APKINDEX.tar.gz")
PACKAGES = "sway grim wtype wlrctl galculator font-dejavu xkeyboard-config dbus seatd libinput jq"
APK = "apk --no-network --repositories-file /dev/null -X /repo/main -X /repo/community --no-progress"
UNPACK = "mkdir /repo && tar -C /repo -xf /dev/vdb"
INSTALL = f"{UNPACK} && {APK} add {PACKAGES}"
RESOLVE = f"{UNPACK} && {APK} add --simulate {PACKAGES}"
MIB = 1 << 20


def fetch(root, name, limit):
    if not 0 < limit <= 256 * MIB:
        raise ValueError("Invalid Alpine member size")
    member = (r"(?:main|community)/aarch64/"
              r"(?:APKINDEX\.tar\.gz|[A-Za-z0-9][A-Za-z0-9+._~-]{1,140}\.apk)")
    if not re.fullmatch(member, name):
        raise ValueError("Invalid Alpine repository member")
    dest = root / name
    dest.parent.mkdir(parents=True, exist_ok=True)
    # Disable curlrc, globbing and redirects. URLs have one fixed HTTPS origin.
    sp.run(["curl", "-q", "--proto", "=https", "--globoff", "-fsS", "--retry", "2",
            "--max-time", "90", "--max-filesize", str(limit), "-o", dest,
            MIRROR + name], check=True)


def select_packages(root, resolution):
    # The guest can only select name/version pairs in the indexes it just
    # authenticated. Neither file names nor URLs come from serial output.
    catalog = {}
    for index in INDEXES:
        with gzip.open(root / index) as f:
            data = f.read(32 * MIB + 1)
        if len(data) > 32 * MIB:
            raise ValueError("Oversized index")
        entry = (rb"\nP:([A-Za-z0-9+._-]+)\nV:([A-Za-z0-9+._~-]+)"
                 rb"\nA:(?:aarch64|noarch)\nS:([0-9]{1,10})\n")
        for pkg, ver, size in re.findall(entry, data):
            filename = (pkg + b"-" + ver + b".apk").decode("ascii")
            catalog[pkg, ver] = (str(Path(index).parent / filename), int(size))

    requested = re.findall(rb"\( *([0-9]+)/([0-9]+)\) Installing (\S+) \((\S+)\)", resolution)
    pairs = {(pkg, ver) for _, _, pkg, ver in requested}
    count = len(pairs)
    if not 1 <= count <= 256 or len(requested) != count or any(
        int(n) != i or int(total) != count for i, (n, total, _, _) in enumerate(requested, 1)
    ):
        raise ValueError("Unexpected apk transaction")
    if not pairs <= catalog.keys():
        raise ValueError("Package missing from authenticated indexes")
    plan = dict(catalog[pair] for pair in pairs)
    if len(plan) != count or sum(plan.values()) > 256 * MIB:
        raise ValueError("Unexpected package set")
    return plan


def archive(root, names, output):
    # Fixed ownership, mode and timestamp for byte-identical input snapshots.
    with tarfile.open(output, "x", format=tarfile.USTAR_FORMAT) as tar:
        for name in sorted(names):
            info = tarfile.TarInfo(name)
            info.size = (root / name).stat().st_size
            with (root / name).open("rb") as src:
                tar.addfile(info, src)


def session(args, disk, command, cancel):
    # Only attach the exact tar we constructed. Both paths interpolated into
    # QEMU drive options live in this private, comma-free temporary directory.
    if cancel.signum:
        raise SystemExit(128 + cancel.signum)
    with tempfile.TemporaryDirectory(dir="/tmp", prefix="uc-apk-") as tmp:
        folder = Path(tmp)
        cmd = run.linux_args(args.boot, folder, True, args.live)
        cmd[cmd.index("-m") + 1] = "2048M"
        link = folder / "repo.tar"
        link.symlink_to(disk.resolve(strict=True))
        cmd += ["-drive", f"file={link},format=raw,if=none,id=repo,readonly=on",
                "-device", "virtio-blk-pci,drive=repo"]
        with sp.Popen(cmd, stdin=sp.PIPE, stdout=sp.PIPE, bufsize=0) as vm:
            def until(marker):
                deadline = time.monotonic() + 90
                log = bytearray()
                while marker not in log:
                    if cancel.signum:
                        raise SystemExit(128 + cancel.signum)
                    if len(log) > MIB or time.monotonic() >= deadline:
                        raise TimeoutError("Unexpected Alpine console")
                    if select.select([vm.stdout], [], [], 0.25)[0]:
                        data = vm.stdout.read(8192)
                        if not data:
                            raise RuntimeError("Alpine console closed")
                        log.extend(data)
                return bytes(log)

            try:
                until(b"localhost login: ")
                vm.stdin.write(b"root\r")
                until(b"localhost:~# ")
                # Match a transformed return code, never the echoed command.
                vm.stdin.write(b"stty -echo && PS1=''; echo UC-READY-$?\r")
                until(b"\nUC-READY-0\r\n")
                vm.stdin.write((command + "; echo UC-STATUS-$?-END\r").encode())
                reply = until(b"-END\r\n").replace(b"\r", b"")
                if b"\nUC-STATUS-0-END\n" not in reply or b"WARNING:" in reply or b"ERROR:" in reply:
                    raise RuntimeError(f"Offline Alpine transaction failed {reply[-500:]!r}")
                return reply
            finally:
                run.stop_linux(vm)


def stage(args, root, cancel):
    for index in INDEXES:
        fetch(root, index, 8 * MIB)
    indexes = root / "index.tar"
    archive(root, INDEXES, indexes)
    plan = select_packages(root, session(args, indexes, RESOLVE, cancel))
    print(f"Fetching {len(plan)} signed Alpine packages", flush=True)

    def download(name):
        if cancel.signum:
            raise SystemExit(128 + cancel.signum)
        fetch(root, name, plan[name])
        if (root / name).stat().st_size != plan[name]:
            raise ValueError(f"Unexpected size for {name}")

    with ThreadPoolExecutor(max_workers=6) as pool:
        list(pool.map(download, plan))
    candidate = root / "repo.tar"
    archive(root, [*INDEXES, *plan], candidate)
    verify = (f"{INSTALL} && apk verify /repo/*/aarch64/*.apk && "
              "which sway swaymsg wtype wlrctl grim galculator jq dbus-run-session")
    reply = session(args, candidate, verify, cancel)
    verified = re.findall(rb"^/repo/(\S+\.apk): OK$", reply, re.MULTILINE)
    if sorted(verified) != sorted(name.encode("ascii") for name in plan):
        raise RuntimeError("Incomplete package signature verification")
    with candidate.open("rb") as f:
        digest = hashlib.file_digest(f, "sha256").hexdigest()
    if cancel.signum:
        raise SystemExit(128 + cancel.signum)
    candidate.chmod(0o400)
    os.link(candidate, args.out)  # Atomic publication, never overwrite another run.
    print(f"{digest}  {args.out}")
    print(f"Guest install command\n{INSTALL}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--boot", type=Path, required=True)
    parser.add_argument("--live", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    if args.out.exists() or args.out.is_symlink():
        parser.error("Choose an unused output path")
    if os.environ.get("NS_BOOT_ADMITTED") not in {"shared", "exclusive"}:
        lease = run.TOOLS / "ns-host-lease"
        os.execv(lease, [lease, "shared", "--purpose", "Unclassic offline APK staging",
                         "--", sys.executable, Path(__file__).resolve(), *sys.argv[1:]])
    cancel = run.Cancellation()
    for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
        signal.signal(sig, cancel.request)
    os.umask(0o077)
    with tempfile.TemporaryDirectory(dir=args.out.parent) as tmp:
        stage(args, Path(tmp), cancel)


if __name__ == "__main__":
    main()
