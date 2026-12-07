"""Derive a profile's guest-OS lifecycle contract FROM THE PROFILE (#974).

The acceptance harness used to carry its own per-profile tables of the expected
`[SYSV] osVersion=` marker and the expected `[ROM-COMPAT-CUTOVER] COMMITTED:` record.
Those tables named exactly four profiles and pinned exactly one System family, so a
9.0.4 or 9.1 boot that reached Finder tomorrow would be reported as a FAILURE by our
own gate: the profile could describe the run, but the harness could not express its
pass.

A profile already declares its whole lifecycle contract in `EXPECT=` -- that string IS
what `ss-slot-boot.sh` asserts, and `--print-resolved` applies `INHERIT=` for us.  So
this module reads the declaration instead of duplicating it: one source of truth per
profile, and a new OS/ROM pair becomes expressible by committing a profile, with no
harness edit.  Strictness is unchanged -- the derived expectation is the exact literal
the profile declares, a profile that declares nothing is REFUSED (never a wildcard),
and an ambiguous declaration (two different SYSV markers) is refused too.

`guest_os_name()` is a DERIVATION RULE, not another per-identity table: the Gestalt
`osVersion` word is BCD, so 0x0921 -> "Mac OS 9.2.1" and 0x0904 -> "Mac OS 9.0.4"
without anyone enumerating versions.

Run the tests:  python3 -m unittest test_sheep_lifecycle   (from SheepShaver/tools/)
"""

from __future__ import annotations

import re
from dataclasses import dataclass
from functools import lru_cache
from pathlib import Path

from . import profiles as profiles_mod

SYSV_PREFIX = "[SYSV] osVersion="
SYSV_RE = re.compile(r"^\[SYSV\] osVersion=0x([0-9a-fA-F]{4})$")
CUTOVER_COMMITTED_PREFIX = "[ROM-COMPAT-CUTOVER] COMMITTED:"


class LifecycleContractError(RuntimeError):
    """The profile does not declare a usable guest-OS lifecycle contract."""


def guest_os_name(os_version: int) -> str:
    """Render a Gestalt `osVersion` BCD word as its Mac OS release name.

    A rule, not a table: 0x0921 -> "Mac OS 9.2.1", 0x0922 -> "Mac OS 9.2.2",
    0x0904 -> "Mac OS 9.0.4", 0x0910 -> "Mac OS 9.1".  A zero bugfix nibble is
    dropped because that is how Apple names those releases.
    """
    if not 0 <= os_version <= 0xFFFF:
        raise LifecycleContractError(f"osVersion 0x{os_version:x} is not a 16-bit word")
    nibbles = [(os_version >> shift) & 0xF for shift in (12, 8, 4, 0)]
    if any(nibble > 9 for nibble in nibbles):
        raise LifecycleContractError(
            f"osVersion 0x{os_version:04x} is not BCD; it names no Mac OS release")
    major = nibbles[0] * 10 + nibbles[1]
    minor, bugfix = nibbles[2], nibbles[3]
    return f"Mac OS {major}.{minor}" + (f".{bugfix}" if bugfix else "")


@dataclass(frozen=True)
class ProfileLifecycle:
    """The guest-OS acceptance contract one profile declares."""

    profile: str
    sysv_marker: str
    os_version: int
    guest_os: str
    cutover_record: str | None = None

    @property
    def has_rom_cutover_contract(self) -> bool:
        return self.cutover_record is not None


def _markers(expect: str) -> list[str]:
    return [marker for marker in expect.split(";;") if marker.strip()]


def from_expect(expect: str, profile: str = "") -> ProfileLifecycle:
    """Parse one profile's resolved EXPECT string into its guest-OS contract.

    Pure: no subprocess, no filesystem.  Raises LifecycleContractError when the
    profile declares no expected System, or declares two different ones.
    """
    markers = _markers(expect)
    sysv = sorted({marker for marker in markers if marker.startswith(SYSV_PREFIX)})
    if not sysv:
        raise LifecycleContractError(
            f"profile {profile!r} declares no expected guest System: its EXPECT has no "
            f"'{SYSV_PREFIX}0xNNNN' marker, so no boot of it can be accepted")
    if len(sysv) > 1:
        raise LifecycleContractError(
            f"profile {profile!r} declares {len(sysv)} different expected Systems "
            f"({', '.join(sysv)}); a pass must be exact")
    match = SYSV_RE.match(sysv[0])
    if match is None:
        raise LifecycleContractError(
            f"profile {profile!r} declares a malformed System marker {sysv[0]!r}; "
            f"expected '{SYSV_PREFIX}0xNNNN'")
    os_version = int(match.group(1), 16)

    cutovers = sorted({marker for marker in markers
                       if marker.startswith(CUTOVER_COMMITTED_PREFIX)})
    if len(cutovers) > 1:
        raise LifecycleContractError(
            f"profile {profile!r} declares {len(cutovers)} different ROM cutover records; "
            f"a pass must be exact")
    return ProfileLifecycle(
        profile=profile,
        sysv_marker=sysv[0],
        os_version=os_version,
        guest_os=guest_os_name(os_version),
        cutover_record=cutovers[0] if cutovers else None,
    )


@lru_cache(maxsize=None)
def for_profile(name: str, slot_boot: Path | None = None) -> ProfileLifecycle:
    """Resolve `name` through ss-slot-boot.sh (INHERIT applied) and derive its contract."""
    resolved = profiles_mod.resolve_profile(name, slot_boot=slot_boot)
    return from_expect(resolved.expect, resolved.name)
