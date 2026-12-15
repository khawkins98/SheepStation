"""One reviewed set of additional desktop applications on the shared VM."""

import hashlib
from mousepad.profiles import (
    ALL_MANAGED,
    CAP_DOCUMENT,
    CAP_GAME,
    CAP_VOLUMES,
    EXPANDED,
    MANIFEST,
    MUX_MANIFEST,
    creator_for_app,
)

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

    editors = selected_editors(args.editors)
    repo, pin = combined.prepare(work, args.repo, editors.values())
    if combined.digest(repo) != pin:
        raise ValueError("combined archive changed")
    return repo, []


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


def mux_shortcuts_with_images(
    work, build, repo, pin, app_ids, *, editor_archives=None, volume_share=False
):
    """Build generic UnclassicApp.bin shortcuts with 'UPrf' v2 records and return PNGs."""
    from icons import decorate_v2, package_pngs
    from icons.experiment import artwork as builtin_artwork, fallback_artwork
    from mousepad.desktop import artwork as desktop_artwork

    template = build / "build/UnclassicApp.bin"
    repo_path, repo_digest = repo
    apps = []
    images = []
    for app_id in app_ids:
        if app_id not in MUX_MANIFEST:
            raise ValueError(f"unapproved manifest app: {app_id}")
        spec = MUX_MANIFEST[app_id]
        if editor_archives is not None and app_id in editor_archives:
            if app_id in MANIFEST:
                pngs = desktop_artwork(*editor_archives[app_id], app_id)
            elif app_id in EXPANDED:
                _verify_expanded_archive(app_id, editor_archives[app_id])
                pngs = builtin_artwork(app_id)
            else:
                raise ValueError("unapproved document application")
        elif spec.icon_paths:
            pngs = package_pngs(
                repo_path, repo_digest, spec.package, dict(spec.icon_paths)
            )
        else:
            pngs = fallback_artwork(app_id)
        caps = spec.caps
        if volume_share and (caps & CAP_DOCUMENT) and not (caps & CAP_GAME):
            caps |= CAP_VOLUMES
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
                caps=caps,
                creator=creator_for_app(app_id),
                app_digest=pin,
                pngs=pngs,
            )
        )
        images.append(pngs)
    return apps, images


def mux_shortcuts(work, build, repo, pin, app_ids, *, editor_archives=None, volume_share=False):
    """Build generic UnclassicApp.bin shortcuts with 'UPrf' v2 records."""
    apps, _ = mux_shortcuts_with_images(
        work,
        build,
        repo,
        pin,
        app_ids,
        editor_archives=editor_archives,
        volume_share=volume_share,
    )
    return apps
