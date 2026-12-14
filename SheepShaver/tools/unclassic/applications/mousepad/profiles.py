"""Reviewed single-process applications. No desktop entry is executable policy."""

from dataclasses import dataclass
import re
from types import MappingProxyType


@dataclass(frozen=True)
class Profile:
    action: int
    label: str
    executable: str
    dependencies: tuple[str, ...] = ()
    # Compare these opaque fields, never parse them into a launch command.
    desktop_args: str = "%U"
    alternate_name: str | None = None
    provider: str | None = None


# UCL1 action numbers are persistent identities shared with Classic code.
# IDs 1 and 2 are featured. Trial request bytes A..E derive from 3..7.
# F and G already mean cancel/status. Action 8 is workspace-only.
MANIFEST = MappingProxyType(
    {
        "mousepad": Profile(3, "Mousepad", "/usr/bin/mousepad"),
        "abiword": Profile(4, "AbiWord", "/usr/bin/abiword"),
        # Pin the symlink target for the worker's /proc/PID/exe comparison.
        "gnumeric": Profile(
            5,
            "Gnumeric",
            "/usr/bin/gnumeric-1.12.60",
            desktop_args="--name org.gnumeric.gnumeric %U",
        ),
        # Without the thumbnail service the first image triggers a modal warning.
        "ristretto": Profile(
            6,
            "Ristretto",
            "/usr/bin/ristretto",
            dependencies=("tumbler",),
            alternate_name="Ristretto Image Viewer",
        ),
    }
)

# Optional expanded workspace applications. Kept separate from MANIFEST so
# standard 4-document workspaces and prepared layers stay unchanged.
EXPANDED = MappingProxyType(
    {
        "libreoffice-writer": Profile(
            7,
            "Writer",
            "/usr/lib/libreoffice/program/soffice.bin",
            dependencies=("libreoffice-gtk",),
            provider="libreoffice-common",
        ),
        "gnome-2048": Profile(8, "2048", "/usr/bin/gnome-2048"),
    }
)

ALL_MANAGED = MappingProxyType({**MANIFEST, **EXPANDED})


def _validate_group(group, allowed_actions, path_pattern):
    actions = set()
    for package, profile in group.items():
        if profile.action not in allowed_actions or profile.action in actions:
            raise ValueError("reserved or duplicate trial action")
        actions.add(profile.action)
        # These tokens are used in a fixed Alpine install command and Go
        # source generation. Reject typos that would introduce syntax.
        for key in (package, *profile.dependencies, *((profile.provider,) if profile.provider else ())):
            if not re.fullmatch("[a-z][a-z0-9-]{0,30}", key):
                raise ValueError("unexpected package key")
        if not re.fullmatch(path_pattern, profile.executable):
            raise ValueError("unexpected program path")
        if not re.fullmatch("[A-Za-z0-9][A-Za-z0-9 -]{0,26}", profile.label):
            raise ValueError("unexpected Finder label")
    return actions


def _validate():
    base = _validate_group(MANIFEST, range(3, 7), r"/usr/bin/[a-z][a-z0-9.-]{0,62}")
    extra = _validate_group(
        EXPANDED,
        range(7, 9),
        r"/usr/(?:bin|lib/libreoffice/program)/[a-z][a-z0-9.-]{0,62}",
    )
    if base & extra:
        raise ValueError("overlapping action IDs")


_validate()
PROFILES = {name: profile.label for name, profile in MANIFEST.items()}
EXPANDED_PROFILES = {name: profile.label for name, profile in EXPANDED.items()}


# Only the standalone host launcher can request these disposable trials.
# They have no action ID, managed channel, volume grant or queued identity.
@dataclass(frozen=True)
class Experiment:
    label: str
    executable: str
    dependencies: tuple[str, ...] = ()


EXPERIMENTS = MappingProxyType({
    "kcalc": Experiment("KCalc", "/usr/bin/kcalc"),
    "gnome-2048": Experiment("2048", "/usr/bin/gnome-2048"),
    "libreoffice-writer": Experiment(
        "Writer", "/usr/lib/libreoffice/program/soffice.bin", ("libreoffice-gtk",)
    ),
})


def executable(package):
    if package not in MANIFEST:
        raise ValueError("unapproved desktop application")
    return MANIFEST[package].executable


def managed_executable(package):
    if package not in ALL_MANAGED:
        raise ValueError("unapproved desktop application")
    return ALL_MANAGED[package].executable


if __name__ == "__main__":
    # Compile a closed table into the Linux worker. It receives only a key
    # via the private bootstrap archive, never a path or command from Mac OS.
    print("package main\nvar approved = map[string]string{")
    for package in ALL_MANAGED:
        print(f'"{package}": "{managed_executable(package)}",')
    print("}")
