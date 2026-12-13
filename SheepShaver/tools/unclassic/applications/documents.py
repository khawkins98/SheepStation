"""One reviewed set of additional desktop applications on the shared VM."""

import hashlib
from pathlib import Path
from mousepad.profiles import MANIFEST

# Match the slots in the Classic profile and Linux manager. These are
# session channels, independent of Software Center trial request bytes.
EDITORS = {"M": "mousepad", "A": "abiword", "G": "gnumeric", "R": "ristretto"}
CHANNELS = "".join(EDITORS)


def media(work, args):
    import combined
    from shared import digest, build_pins

    build = args.build / "trials"
    helper = build / "library-helper"
    if digest(helper) != build_pins(build).get("library-helper"):
        raise ValueError("unexpected document helper")
    repo, pin = combined.prepare(work, args.repo, EDITORS.values())
    if digest(repo) != pin:
        raise ValueError("combined archive changed")
    # Keep command arguments separate from any guest-supplied string.
    # The offline installer checks the package owner for every target.
    manifest = work / "editors"
    manifest.write_text(
        "".join(
            f"{key} {name} {MANIFEST[name].executable} {' '.join(MANIFEST[name].dependencies)}\n"
            for key, name in EDITORS.items()
        )
    )
    return repo, [
        ("library-helper", helper),
        ("editor-sway.conf", Path(__file__).parent / "mousepad/sway.conf"),
        ("editors", manifest),
    ]


def shortcuts(work, build, pin, archives):
    from icons import macbinary
    from mousepad.desktop import artwork

    template = (build / "build/UnclassicApp.bin").read_bytes()
    if hashlib.sha256(template).hexdigest() != pin:
        raise ValueError("unapproved document template")
    apps, images = [], []
    for slot, name in EDITORS.items():
        label = MANIFEST[name].label
        pngs = artwork(*archives[name], name)
        target = work / (label + ".bin")
        with target.open("xb") as out:
            out.write(macbinary(template, label, pngs, slot=slot))
        apps.append(target)
        images.append(pngs)
    return apps, images


def relay_options(slot, hello):
    from mousepad.launch import identity, Views, library_allowed

    # A new worker PID and view history belong to one launch generation.
    pid = identity(hello, EDITORS[slot])
    return dict(allowed=library_allowed, telemetry=Views(pid))
