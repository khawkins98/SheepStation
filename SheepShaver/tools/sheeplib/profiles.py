"""Read boot profiles WITHOUT re-implementing the .profile format (#355).

ss-slot-boot.sh owns .profile parsing, including INHERIT= resolution and the anti-';' guard.
Re-implementing that here would be a second parser free to drift from the one that actually
launches boots -- so instead we shell out to `ss-slot-boot.sh --print-resolved`, which is a
pure config query (no slot acquired, no binary required).

That makes the shell the single source of truth and this module a thin reader of it.
"""

from __future__ import annotations

import shutil
import subprocess
from dataclasses import dataclass, field
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parent.parent
SLOT_BOOT = TOOLS_DIR / "ss-slot-boot.sh"
PROFILES_DIR = TOOLS_DIR / "boot-profiles"


class ProfileError(RuntimeError):
    """The profile could not be resolved (missing, cyclic, or malformed)."""


@dataclass
class ResolvedProfile:
    """One profile as ss-slot-boot.sh resolves it."""

    name: str
    chain: list[str] = field(default_factory=list)
    label: str = ""
    timeout: int = 0
    prefs: str = ""
    binary: str = ""
    expect: str = ""
    absent: str = ""
    reached: str = ""
    assets: list[str] = field(default_factory=list)
    ata_image: str = ""
    harness_diagnostics: bool = True
    env: list[str] = field(default_factory=list)
    env_defaults: list[str] = field(default_factory=list)
    env_perslot: list[str] = field(default_factory=list)

    @property
    def env_map(self) -> dict[str, str]:
        """Effective K->V, later-wins, exactly as env(1) would see it."""
        out: dict[str, str] = {}
        for tok in self.env:
            if "=" in tok:
                key, val = tok.split("=", 1)
                out[key] = val
        return out

    @property
    def inherits(self) -> list[str]:
        """Ancestors, parent-first, excluding this profile itself."""
        return [p for p in self.chain if p != self.name]


# Support tiers for `sheep profiles`, keyed on the ROM asset a profile declares (#2503).
# Why the ROM: the support policy is stated per ROM family x OS
# (docs/newworld-boot/BOOT-PAIRING-MATRIX.md#soft-deprecation-policy). Universal Mac OS 9.2.2
# with its own v02.28 ROM is the one supported product path; every other pairing stays
# available but is an advanced, best-effort option. Deriving the tier from ASSETS= keeps it
# data-driven: a new profile is grouped correctly without editing a list here.
# What a tier does NOT establish: that every overlay in a "supported" profile is
# product-qualified (newworld-e2e-v0228 is an acceptance gate, not a user launcher), or that
# an "advanced" profile is broken. It only says which side of the support policy the pinned
# ROM puts the recipe on. A profile with no ROM asset is "unclassified", never "supported".
SUPPORT_TIERS: tuple[tuple[str, str], ...] = (
    ("supported", "Supported: Mac OS 9.2.2 with its own v02.28 ROM"),
    ("launcher-base", "Product launcher bases: the caller (SheepStation, or `sheep boot` "
                      "media selection) supplies the ROM and prefs"),
    ("advanced-newworld", "Advanced: other NewWorld ROM / Mac OS 9 pairings and diagnostic "
                          "rigs (best effort)"),
    ("advanced-oldworld", "Advanced: OldWorld Mac OS 8.6 / ROM 1.1 (softly deprecated)"),
    ("research", "Research: Copland and other non-product spikes"),
    ("unclassified", "Unclassified: no ROM asset declared"),
)
SUPPORTED_ROM_ASSET = "rom-newworld-922"
# The one explicit exception to the ROM rule. These bases declare the v02.27 ROM only as a
# preflight fallback; in use, SheepStation passes the VM's own prefs (and ROM) after `--`, and
# the per-family children (the -v0228 profiles etc.) pin the real ROM. Grouping them by that
# fallback would label the shipping launcher contract "advanced". Keep this set to bases that
# never boot without a caller-supplied ROM/prefs; a pinned diagnostic must not be added here.
LAUNCHER_BASE_PROFILES = frozenset({"newworld-product-base", "newworld-product",
                                    "newworld-native-product"})


def support_tier(profile: "ResolvedProfile") -> str:
    """Return the SUPPORT_TIERS key for a resolved profile (see the comment above)."""
    roms = [name for name in profile.assets if name.startswith("rom-")]
    if SUPPORTED_ROM_ASSET in roms:
        return "supported"
    if profile.name in LAUNCHER_BASE_PROFILES:
        return "launcher-base"
    if any(name.startswith("rom-copland") for name in roms):
        return "research"
    if "rom-oldworld" in roms:
        return "advanced-oldworld"
    if any(name.startswith("rom-newworld") for name in roms):
        return "advanced-newworld"
    return "unclassified"


def list_profiles(profiles_dir: Path | None = None) -> list[str]:
    """Committed profile names, excluding the _template scaffold."""
    d = profiles_dir or PROFILES_DIR
    if not d.is_dir():
        return []
    return sorted(p.stem for p in d.glob("*.profile") if not p.stem.startswith("_"))


def resolve_profile(name: str, *, slot_boot: Path | None = None,
                    extra_env: list[str] | None = None) -> ResolvedProfile:
    """Ask ss-slot-boot.sh for the fully resolved launch config of `name`."""
    script = slot_boot or SLOT_BOOT
    if not script.exists():
        raise ProfileError(f"ss-slot-boot.sh not found: {script}")

    cmd: list[str] = []
    if not script.stat().st_mode & 0o111:
        # Not executable (e.g. a fresh checkout with odd modes): drive it via bash.
        bash = shutil.which("bash") or "/bin/bash"
        cmd.append(bash)
    cmd += [str(script), "--print-resolved", "--profile", name]
    for tok in extra_env or []:
        cmd += ["--env", tok]

    try:
        proc = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
    except subprocess.TimeoutExpired as exc:
        raise ProfileError(
            f"timed out resolving profile '{name}' after {exc.timeout}s"
        ) from exc
    if proc.returncode != 0:
        detail = (proc.stderr or proc.stdout).strip()
        raise ProfileError(f"could not resolve profile '{name}': {detail}")

    fields: dict[str, str] = {}
    for line in proc.stdout.splitlines():
        if "=" in line:
            key, val = line.split("=", 1)
            fields[key] = val

    try:
        timeout = int(fields.get("timeout", "0"))
    except ValueError:
        timeout = 0

    return ResolvedProfile(
        name=fields.get("profile", name),
        chain=fields.get("chain", "").split(),
        label=fields.get("label", ""),
        timeout=timeout,
        prefs=fields.get("prefs", ""),
        binary=fields.get("binary", ""),
        expect=fields.get("expect", ""),
        absent=fields.get("absent", ""),
        reached=fields.get("reached", ""),
        assets=fields.get("assets", "").split(),
        ata_image=fields.get("ata_image", ""),
        harness_diagnostics=fields.get("harness_diagnostics", "1").strip().lower()
            in ("1", "true", "yes"),
        env=fields.get("env", "").split(),
        env_defaults=fields.get("env_defaults", "").split(),
        env_perslot=fields.get("env_perslot", "").split(),
    )
