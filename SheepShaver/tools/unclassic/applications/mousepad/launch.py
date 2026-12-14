"""Launch and media preparation helpers for unclassic desktop profiles."""

import io
import os
from pathlib import Path
import re
import select
import string

HERE = Path(__file__).resolve().parent
sys_path = str(HERE.parent)
import sys
if sys_path not in sys.path:
    sys.path.insert(0, sys_path)
import shared
from shared import run
from mousepad.profiles import EXPERIMENTS, MANIFEST, PROFILES, executable

# Never enable these actions for a browser or forward arbitrary keysyms.
KEYS = frozenset(
    b"space backspace enter escape tab period minus up down left right "
    b"pageup pagedown home new window open save saveas close quit undo all "
    b"cut copy paste find".split()
)


def _click_allowed(line):
    m = re.fullmatch(rb"UW CLICK ([0-9]{1,3}) ([0-9]{1,3})", line)
    return bool(m and int(m[1]) < 512 and int(m[2]) < 384)


def allowed(line, browser):
    if browser:
        return False
    if line.startswith(b"UW KEY ") and line.endswith(b" 0"):
        key = bytes(line[7:-2])
        return key in KEYS or re.fullmatch(rb"[A-Za-z0-9]", key) is not None
    return line == b"UW GET 0 0" or _click_allowed(line)


# Keep the named period and minus tokens in both modes. All other
# printable ASCII symbols are single-byte keys in library mode only.
SYMBOL_COMMANDS = frozenset(
    f"UW KEY {key} 0".encode("ascii") for key in string.punctuation if key not in ".-"
)


def library_allowed(line, browser):
    return not browser and (allowed(line, False) or bytes(line) in SYMBOL_COMMANDS)


class Views:
    """Require one bounded, title-free Sway observation per revision."""

    def __init__(self, pid):
        self.pid = pid
        self.pending = False

    def __call__(self, record, revision):
        if record.startswith(b"UR "):
            if not self.pending:
                raise ValueError("frame without view metadata")
            self.pending = False
            return False
        if (
            self.pending
            or len(record) > 64
            or not re.fullmatch(
                rb"UT [1-9][0-9]{0,9} [1-9][0-9]{0,9} [1-9][0-9]{0,19} [0-9]{1,3} [0-9]{1,3}",
                record,
            )
        ):
            raise ValueError("unexpected view record")
        seq, pid, node, tiled, floating = map(int, record.split()[1:])
        if seq != revision or pid != self.pid or not 1 <= tiled + floating <= 128:
            raise ValueError("view does not match selected process")
        print("UT", seq, pid, node, tiled, floating, flush=True)
        self.pending = True
        return True


def shortcut(work, template, repo, digest, app):
    from icons import macbinary
    from mousepad.desktop import artwork

    label = EXPERIMENTS[app].label if app in EXPERIMENTS else PROFILES[app]
    data = template.read_bytes()
    if data[69:73] != b"UcLb":
        raise ValueError("unexpected library template")
    if app in EXPERIMENTS:
        from icons.experiment import artwork as builtin
        images = builtin(app)
    else:
        images = artwork(repo, digest, app)
    target = work / (label + ".bin")
    with target.open("xb") as out:
        out.write(macbinary(data, label, images))
    return target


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


def prepare(args, work):
    app = getattr(args, "app", None)
    if app in EXPERIMENTS:
        if any(getattr(args, key, None) is not None
               for key in ("prepared", "volume_build", "workspace_disk")):
            raise ValueError("isolated trials cannot use layers or sharing")
    elif app is not None:
        executable(app)  # Reject unapproved callers of the Python entry point.
    volume = getattr(args, "volume_build", None)
    if volume is not None and not app:
        raise ValueError("volume sharing requires an approved library app")
    helper = "library-helper" if app else "helper"
    template = "build/Library.bin" if app else "build/Mousepad.bin"
    pins = shared.build_pins(args.build)
    for name in (helper, template):
        if shared.digest(args.build / name) != pins.get(name):
            raise ValueError("unapproved build input: " + name)
    repo = Path(args.repo[0]).resolve(strict=True)
    if shared.digest(repo) != args.repo[1]:
        raise ValueError("unapproved Alpine repository")
    assets = work / "assets"
    assets.mkdir()
    prepared = getattr(args, "prepared", None)
    disk = layer_disk(app, prepared) if prepared else repo
    (assets / "repo.tar").symlink_to(disk)
    extra = [shared.PLATINUM] if app else []
    if volume is not None:
        from icons.terminal import volume_shortcut

        # A separate, host-approved build supplies both halves of sharing.
        # Nothing in the application package can opt a trial into D.
        pins = shared.build_pins(volume)
        if shared.digest(volume / "volume") != pins.get("volume"):
            raise ValueError("unapproved volume helper")
        template_name = "build/VolumeShare.bin"
        share = volume_shortcut(work, volume / template_name, pins.get(template_name))
        extra.append(("volume", volume / "volume"))
    if prepared:
        extra.append(("restore.sh", HERE.parent / "prepared/restore.sh"))
        print("Verified read-only installation", app, flush=True)
    import tarfile

    with tarfile.open(assets / "helper.tar", "x", format=tarfile.USTAR_FORMAT) as tar:
        for name, path in [
            ("helper", args.build / helper),
            ("start.sh", HERE.parent / "start.sh"),
            ("sway.conf", HERE / "sway.conf"),
        ] + extra:
            with path.open("rb") as src:
                entry = tarfile.TarInfo(name)
                entry.size = os.fstat(src.fileno()).st_size
                entry.mode = 0o755 if name in ("helper", "volume") else 0o644
                tar.addfile(entry, src)
        if prepared:
            from prepared.cache import add_profile

            add_profile(tar, app)
        if app:
            # Linux consumes a single host-generated record. Keep the
            # worker's profile ID distinct from the privileged install inputs.
            profile = EXPERIMENTS[app] if app in EXPERIMENTS else MANIFEST[app]
            fields = (app, profile.executable, *profile.dependencies)
            for name, value in (
                ("profile", app),
                ("install-profile", " ".join(fields) + "\n"),
            ):
                data = value.encode("ascii")
                entry = tarfile.TarInfo(name)
                entry.size = len(data)
                entry.mode = 0o444
                tar.addfile(entry, io.BytesIO(data))
    if app:
        items = [shortcut(work, args.build / template, repo, args.repo[1], app)]
        if volume is not None:
            items.append(share)
        return shared.session_media(work, items, args, folder=True)
    return run.media(work, args.build / template, args.system)


def identity(hello, app):
    # The helper has checked /proc/<pid>/exe against its own compiled
    # manifest. Require that same executable here before starting the Mac.
    if app is None:
        marker, path = b"MOUSEPAD", b"/usr/bin/mousepad"
    elif app in EXPERIMENTS:
        marker, path = b"LIBRARY", EXPERIMENTS[app].executable.encode("ascii")
    else:
        marker, path = b"LIBRARY", executable(app).encode("ascii")
    match = re.fullmatch(marker + rb" ([1-9][0-9]{0,9}) " + re.escape(path), hello)
    if not match:
        raise ValueError("unexpected application")
    return int(match[1])


class Companion:
    def __init__(self, linux):
        self.linux = linux

    def poll(self):
        # After bootstrap, helper exit is the only further serial activity.
        # A virtio port can stay open on the host after guest process death.
        if select.select([self.linux.stdout], [], [], 0)[0]:
            return 1
        return self.linux.poll()
