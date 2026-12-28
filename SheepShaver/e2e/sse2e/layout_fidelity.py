"""Fail-closed classification for guest keyboard-layout acceptance (#789).

The live scenario writes folder names because a stopped HFS catalog is a stronger
consumer observable than pixels or an emulator input trace: Mac OS itself must have
interpreted the ADB positions through its active KCHR and committed the result.
"""
from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path

from .bootvol import HfsVolume, identify_block0


FIXTURE_SIZE = 4 * 1024 * 1024 * 1024


def expected_names(nonce: str) -> dict[str, str]:
    """Names unique to one run; decimal digits survive both measured KCHRs unchanged."""
    if len(nonce) != 6 or not nonce.isascii() or not nonce.isdigit():
        raise ValueError("layout-fidelity nonce must be exactly six ASCII digits")
    return {
        "us_position": f"{nonce}1y",
        "x_control": f"{nonce}2x",
        "dead_key": f"{nonce}3é",
        "swiss_position": f"{nonce}4z",
    }


@dataclass(frozen=True)
class FixtureEvidence:
    image_type: str
    size: int
    volume_name: str
    system_version: str
    kchr_ids: tuple[int, ...]

    @property
    def qualified(self) -> bool:
        """Match the one guest/UI fixture whose custom-list coordinates were measured."""
        return (
            self.image_type == "bare-hfs"
            and self.size == FIXTURE_SIZE
            and self.volume_name == "emu  mac"
            and self.system_version == "8.6"
            and 0 in self.kchr_ids       # U.S.
            and 19 in self.kchr_ids      # Swiss German
        )


def inspect_fixture(path: Path) -> FixtureEvidence:
    """Read the fixture's actual HFS structures instead of trusting its filename.

    The Keyboard control panel does not expose its custom list to UI Dump, so the
    live gate necessarily uses one measured checkbox offset. Qualifying the image
    by size, volume, System version, and both KCHR resources prevents a renamed or
    revised disk from silently inheriting that coordinate.
    """
    with path.open("rb") as fh:
        image_type = identify_block0(fh.read(512))
        fh.seek(0)
        vol = HfsVolume(fh, 0)
        files, folders = vol.catalog_records()
        system_folder = next(
            (folder for folder in folders
             if folder.dirid == vol.blessed and folder.name == "System Folder"),
            None,
        )
        system = next(
            (entry for entry in files
             if system_folder is not None
             and entry.parent == system_folder.dirid
             and entry.name == "System"),
            None,
        )
        version = vol.read_vers(system) if system is not None else None
        kchr_ids = tuple(vol.read_resource_ids(system, b"KCHR")) if system is not None else ()
        return FixtureEvidence(
            image_type=image_type,
            size=path.stat().st_size,
            volume_name=vol.volname,
            system_version=version[1] if version else "",
            kchr_ids=kchr_ids,
        )


@dataclass(frozen=True)
class Verdict:
    ok: bool
    reason: str
    observed: dict[str, str]


def folder_names(path: Path) -> set[str]:
    """Read only folders at the volume root or on its desktop, with the disk stopped."""
    with path.open("rb") as fh:
        _, folders = HfsVolume(fh, 0).catalog_records()
    parents = {2}  # Classic HFS root CNID
    parents.update(f.dirid for f in folders if f.parent == 2 and f.name == "Desktop Folder")
    return {f.name for f in folders if f.parent in parents}


def classify_names(names: set[str], expected: dict[str, str]) -> Verdict:
    """Require every distinct guest result; an absent control makes the run fail closed."""
    observed = {
        arm: name if name in names else ""
        for arm, name in expected.items()
    }
    missing = [arm for arm, value in observed.items() if not value]
    if not missing:
        return Verdict(
            True,
            "the same KeyY position produced U.S. 'y' then Swiss-German 'z'; "
            "ADB KeyX produced 'x'; U.S. Option-e,e composed 'é'",
            observed,
        )

    diagnostics = []
    nonce = expected["us_position"][:-2]
    if "us_position" in missing and f"{nonce}1z" in names:
        diagnostics.append("KeyY produced 'z' before selecting Swiss German")
    if "swiss_position" in missing and f"{nonce}4y" in names:
        diagnostics.append("KeyY stayed 'y' after selecting Swiss German; the guest layout did not change")
    if "dead_key" in missing:
        diagnostics.append("the Option-e,e dead-key sequence did not commit composed 'é'")
    if "x_control" in missing:
        diagnostics.append("the ADB KeyX control did not commit 'x'")
    if not diagnostics:
        diagnostics.append("one or more guest-created names were absent from the stopped disk")
    return Verdict(False, "; ".join(diagnostics), observed)
