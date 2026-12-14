"""One reviewed set of additional desktop applications on the shared VM."""

import hashlib
from pathlib import Path
from mousepad.profiles import ALL_MANAGED, EXPANDED, MANIFEST, MUX_MANIFEST, creator_for_app

# Match the slots in the Classic profile and Linux manager. These are
# session channels, independent of Software Center trial request bytes.
EDITORS = {"M": "mousepad", "A": "abiword", "G": "gnumeric", "R": "ristretto"}
EXTRA_EDITORS = {"L": "libreoffice-writer", "P": "gnome-2048"}
ALL_EDITORS = {**EDITORS, **EXTRA_EDITORS}
CHANNELS = "".join(EDITORS)
EXPANDED_CHANNELS = "".join(ALL_EDITORS)
MIB = 1 << 20


def selected_editors(archives):
    if archives is None:
        raise ValueError("documents require an approved workspace")
    names = set(archives)
    if names == set(ALL_EDITORS.values()):
        return ALL_EDITORS
    if names == set(EDITORS.values()):
        return EDITORS
    raise ValueError("documents require an approved workspace")


def media(work, args):
    import combined
    from shared import digest, build_pins

    editors = selected_editors(args.editors)
    build = args.build / "trials"
    helper = build / "library-helper"
    if digest(helper) != build_pins(build).get("library-helper"):
        raise ValueError("unexpected document helper")
    repo, pin = combined.prepare(work, args.repo, editors.values())
    if digest(repo) != pin:
        raise ValueError("combined archive changed")
    # Keep command arguments separate from any guest-supplied string.
    # The offline installer checks the package owner for every target.
    manifest = work / "editors"
    manifest.write_text(
        "".join(
            f"{key} {name} {ALL_MANAGED[name].executable} {' '.join(ALL_MANAGED[name].dependencies)}\n"
            for key, name in editors.items()
        )
    )
    return repo, [
        ("library-helper", helper),
        ("editor-sway.conf", Path(__file__).parent / "mousepad/sway.conf"),
        ("editors", manifest),
    ]


def _verify_expanded_archive(name, archive):
    from shared import digest

    path, expected = archive
    limit = (448 if name == "libreoffice-writer" else 300) * MIB
    if (
        path.is_symlink()
        or not path.is_file()
        or path.stat().st_size > limit
        or digest(path) != expected
    ):
        raise ValueError("unapproved expanded application archive")


def shortcuts(work, build, pin, archives):
    from icons import macbinary
    from icons.experiment import artwork as builtin_artwork
    from mousepad.desktop import artwork

    editors = selected_editors(archives)
    template = (build / "build/UnclassicApp.bin").read_bytes()
    if hashlib.sha256(template).hexdigest() != pin:
        raise ValueError("unapproved document template")
    apps, images = [], []
    for slot, name in editors.items():
        label = ALL_MANAGED[name].label
        if name in MANIFEST:
            pngs = artwork(*archives[name], name)
        elif name in EXPANDED:
            _verify_expanded_archive(name, archives[name])
            pngs = builtin_artwork(name)
        else:
            raise ValueError("unapproved document application")
        target = work / (label + ".bin")
        with target.open("xb") as out:
            out.write(macbinary(template, label, pngs, slot=slot))
        apps.append(target)
        images.append(pngs)
    return apps, images


def relay_options(slot, hello):
    from mousepad.launch import Views, library_allowed
    from mousepad.profiles import managed_executable
    import re

    # A new worker PID and view history belong to one launch generation.
    app = ALL_EDITORS[slot]
    path = managed_executable(app).encode("ascii")
    match = re.fullmatch(rb"LIBRARY ([1-9][0-9]{0,9}) " + re.escape(path), hello)
    if not match:
        raise ValueError("unexpected application")
    return dict(allowed=library_allowed, telemetry=Views(int(match[1])))


def mux_shortcuts(work, build, repo, pin, app_ids):
    """Build generic UnclassicApp.bin shortcuts with 'UPrf' v2 records."""
    from icons import decorate_v2

    template = build / "build/UnclassicApp.bin"
    repo_path, repo_digest = repo
    apps = []
    for app_id in app_ids:
        if app_id not in MUX_MANIFEST:
            raise ValueError(f"unapproved manifest app: {app_id}")
        spec = MUX_MANIFEST[app_id]
        if not spec.icon_paths:
            raise ValueError(f"manifest app missing icon_paths: {app_id}")
        apps.append(
            decorate_v2(
                work,
                template,
                repo_path,
                repo_digest,
                app_id=spec.app_id,
                title=spec.title,
                package=spec.package,
                icon_paths=dict(spec.icon_paths),
                caps=spec.caps,
                creator=creator_for_app(app_id),
                app_digest=pin,
            )
        )
    return apps
