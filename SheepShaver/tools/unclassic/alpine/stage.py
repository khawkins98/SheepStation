"""Build an offline Wayland repository using two disposable Alpine 3.25 boots.

Run with Python 3.11+ on Apple silicon. Supply the same --boot and --live as
../run.py, plus --out NEW_REPO_TAR. The Mac only downloads signed metadata
and packages. Alpine resolves, verifies and installs entirely in guest RAM.
Use --browser, --applications or --mousepad for the other fixed profiles.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import gzip
import hashlib
import os
from pathlib import Path
import re
import select
import subprocess as sp
import sys
import tarfile
import tempfile
import time

_HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(_HERE.parent))
import run
_APPS_DIR = str(_HERE.parent / "applications")
if _APPS_DIR not in sys.path:
    sys.path.insert(0, _APPS_DIR)
from mousepad.profiles import MUX_MANIFEST, WAYVNC_DEFAULT_APPS, mux_stage_packages

MIRROR = "https://dl-cdn.alpinelinux.org/alpine/v3.25/"
INDEXES = ("main/aarch64/APKINDEX.tar.gz", "community/aarch64/APKINDEX.tar.gz")
PACKAGES = "sway grim wtype wlrctl {app} font-dejavu xkeyboard-config dbus seatd libinput jq"
APK = "apk --no-network --repositories-file /dev/null -X /repo/main -X /repo/community --no-progress"
UNPACK = "mkdir /repo && tar -C /repo -xf /dev/vdb"
MIB = 1 << 20


# Separate from the normal catalogue. These archives can only be used
# by the standalone, offline launcher, never by a guest package request.
TRIALS = {
    "kcalc": ("kcalc", "/usr/bin/kcalc"),
    "gnome-2048": ("gnome-2048", "/usr/bin/gnome-2048"),
    "libreoffice-writer": ("libreoffice-writer libreoffice-gtk",
                           "/usr/lib/libreoffice/program/soffice.bin"),
}


def commands(browser, *, applications=False, mousepad=False, trial=None, wayvnc=False, wayvnc_apps=None):
    # These are complete host-selected profiles. Do not interpolate a
    # package name or a desktop entry into the root shell.
    if sum(map(bool, (browser, applications, mousepad, trial is not None, wayvnc))) > 1:
        raise ValueError("conflicting package profiles")
    if wayvnc or applications:
        selected = WAYVNC_DEFAULT_APPS if wayvnc and wayvnc_apps is None else (
            ("firefox", "galculator") if applications else tuple(wayvnc_apps)
        )
        for app_id in selected:
            if app_id not in MUX_MANIFEST:
                raise ValueError(f"unapproved manifest app: {app_id}")
        app_pkgs, executables = mux_stage_packages(selected)
        packages = (
            "sway wayvnc neatvnc aml dbus font-dejavu xkeyboard-config "
            + " ".join(app_pkgs)
        )
        resolve = f"{UNPACK} && {APK} add --simulate {packages}"
        install = f"{UNPACK} && {APK} add {packages}"
        exe_checks = " && ".join(f"test -x {exe}" for exe in executables)
        verify = (
            f"{install} && apk verify /repo/*/aarch64/*.apk && "
            f"which sway wayvnc dbus-run-session && "
            f"{exe_checks} && "
            f"apk info -e wayvnc neatvnc aml sway {' '.join(app_pkgs)} && "
            f"wayvnc --version"
        )
        return resolve, install, verify
    if trial is not None:
        if trial not in TRIALS:
            raise ValueError("unknown standalone trial")
        fixed, binary = TRIALS[trial]
        packages = "sway grim dbus font-dejavu xkeyboard-config " + fixed
        install = f"{UNPACK} && {APK} add {packages}"
        return (f"{UNPACK} && {APK} add --simulate {packages}", install,
                f"{install} && apk verify /repo/*/aarch64/*.apk && test -x {binary}")
    if mousepad:
        app = "mousepad"
    else:
        app = "firefox" if browser else "galculator"
    packages = PACKAGES.format(app=app)
    resolve = f"{UNPACK} && {APK} add --simulate {packages}"
    install = f"{UNPACK} && {APK} add {packages}"
    verify = (f"{install} && apk verify /repo/*/aarch64/*.apk && "
              f"which sway swaymsg wtype wlrctl grim {app} jq dbus-run-session")
    return resolve, install, verify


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


def _version_at_least(version_bytes, minimum):
    text = version_bytes.decode("ascii", "strict").split("-", 1)[0]
    parts = []
    for piece in text.split("."):
        if not piece.isdigit():
            return False
        parts.append(int(piece))
    while len(parts) < len(minimum):
        parts.append(0)
    return tuple(parts[: len(minimum)]) >= minimum


def select_packages(root, resolution, *, writer=False, wayvnc=False):
    # The Writer + GTK closure on Alpine 3.25 needs 309 packages and
    # 383 MiB. The wayvnc + Firefox + Geany closure needs slightly more than
    # 256 MiB/packages because of neatvnc/ffmpeg. Keep normal profiles capped.
    if writer:
        max_count, max_mib = 384, 448
    elif wayvnc:
        max_count, max_mib = 320, 384
    else:
        max_count, max_mib = 256, 256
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
    if not 1 <= count <= max_count or len(requested) != count or any(
        int(n) != i or int(total) != count for i, (n, total, _, _) in enumerate(requested, 1)
    ):
        raise ValueError("Unexpected apk transaction")
    if not pairs <= catalog.keys():
        raise ValueError("Package missing from authenticated indexes")
    if wayvnc:
        versions = {pkg: ver for pkg, ver in pairs}
        for required in (b"wayvnc", b"neatvnc"):
            if required not in versions or not _version_at_least(versions[required], (0, 9)):
                raise ValueError(f"Expected {required.decode()} >= 0.9")
        if b"aml" not in versions:
            raise ValueError("Missing required aml package")
    plan = dict(catalog[pair] for pair in pairs)
    if len(plan) != count or sum(plan.values()) > max_mib * MIB:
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
        cmd[cmd.index("-m") + 1] = (
            "4096M"
            if args.browser
            or args.applications
            or getattr(args, "trial", None)
            or getattr(args, "wayvnc", False)
            else "2048M"
        )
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


def stage(args, root, cancel, *, desktop_receipt=False):
    for index in INDEXES:
        fetch(root, index, 8 * MIB)
    indexes = root / "index.tar"
    archive(root, INDEXES, indexes)
    trial = getattr(args, "trial", None)
    wayvnc = getattr(args, "wayvnc", False)
    wayvnc_mux = bool(wayvnc or args.applications)
    if desktop_receipt and (trial is not None or wayvnc):
        raise ValueError("standalone profile cannot populate a catalogue")
    resolve, install, verify = commands(
        args.browser,
        applications=args.applications,
        mousepad=args.mousepad,
        trial=trial,
        wayvnc=wayvnc,
        wayvnc_apps=getattr(args, "wayvnc_apps", None),
    )
    plan = select_packages(
        root,
        session(args, indexes, resolve, cancel),
        writer=trial == "libreoffice-writer",
        wayvnc=wayvnc_mux,
    )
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
    if desktop_receipt:
        if args.mousepad:
            raise ValueError("unsupported desktop profile")
        names = ("firefox", "galculator") if args.applications else (
            "firefox" if args.browser else "galculator",)
        # Read only fixed installed paths. Encode desktop metadata so it can
        # never impersonate a console marker or a package verification line.
        for name in names:
            verify += (f" && apk info --who-owns /usr/share/applications/{name}.desktop"
                       f" && echo UC-BEGIN-{name} && "
                       f"base64 /usr/share/applications/{name}.desktop && echo UC-DONE")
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
    print(f"Guest install command\n{install}")
    return digest, plan, reply


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--boot", type=Path, required=True)
    parser.add_argument("--live", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    profiles = parser.add_mutually_exclusive_group()
    profiles.add_argument("--applications", action="store_true", help="Stage Firefox and Galculator together")
    profiles.add_argument("--mousepad", action="store_true", help="Stage Mousepad only")
    profiles.add_argument("--trial", choices=TRIALS, help="Standalone application trial only")
    profiles.add_argument("--wayvnc", action="store_true", help="Stage Sway + wayvnc (>=0.9) + manifest apps")
    profiles.add_argument("--browser", action="store_true", help="Stage Firefox instead of Galculator")
    parser.add_argument(
        "--wayvnc-apps",
        nargs="+",
        choices=tuple(MUX_MANIFEST),
        help="Override manifest app IDs staged with --wayvnc",
    )
    args = parser.parse_args()
    if args.wayvnc_apps and not args.wayvnc:
        parser.error("--wayvnc-apps requires --wayvnc")
    if args.out.exists() or args.out.is_symlink():
        parser.error("Choose an unused output path")
    cancel = run.admission()
    os.umask(0o077)
    with tempfile.TemporaryDirectory(dir=args.out.parent) as tmp:
        stage(args, Path(tmp), cancel)


if __name__ == "__main__":
    main()
