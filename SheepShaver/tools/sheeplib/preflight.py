"""Decide whether a boot can succeed BEFORE launching it (#355).

WHY: the two most common HEAVY failures were both discoverable in advance but weren't
checked, so each cost a full timeout or worse:

  * a missing NS_M18_ATA_IMAGE is only a WARNING in the emulator
    (main_unix.cpp:3712-3727) -- the boot runs the whole 150 s and then fails its EXPECT
  * an explicitly selected MacOS.elf override must resolve and match before launch; when no
    override is staged, #357's loader extracts the identity-matched payload from the ROM

A stale binary is the third: editing a source and not rebuilding, then reading the old
binary's results as a logic bug (the standing `stale_build_struct_offsets` footgun).

Every check here is cheap and pure. Nothing in this module launches or mutates anything.
"""

from __future__ import annotations

import os
import subprocess
from dataclasses import dataclass, field
from pathlib import Path

from . import assets as assets_mod
from . import hfs as hfs_mod
from .profiles import ResolvedProfile

TOOLS_DIR = Path(__file__).resolve().parent.parent
SHEEPSHAVER_DIR = TOOLS_DIR.parent
DEFAULT_BINARY = SHEEPSHAVER_DIR / "src" / "Unix" / "SheepShaver"
CHECK_BUILD_FRESH = TOOLS_DIR / "core" / "check-build-fresh.sh"

OK = "ok"
WARN = "warn"
FAIL = "fail"


SCOPE_BOOT = "boot"
# "build" is the TREE itself: configured, built, linked dylibs on disk. It is separate from
# "boot" because `--require e2e` NARROWS the gate to the harness's own needs, and the build is the
# one thing both modes need -- a harness on an unbuildable tree is genuinely not ready, whereas a
# missing pinned NewWorld ROM does not stop `make e2e`, which resolves its own assets.
SCOPE_BUILD = "build"


@dataclass
class Check:
    """One preflight finding.

    `scope` says what the finding is needed FOR, and therefore who it should block. "build" is
    the tree itself and gates in every mode. "boot" means "this stops the emulator booting at
    all" -- the question `sheep doctor`'s exit code has always answered. Other scopes (today:
    "e2e", from `readiness_e2e.py`) are reported with their tag and gate only when the caller
    asked for that scope, so a developer who never runs the e2e harness is not told their tree is
    broken because it lacks the harness's venv -- and, symmetrically, `make e2e-setup` is not
    blocked on proprietary boot assets its harness never opens.
    """

    name: str
    status: str
    detail: str = ""
    remedy: str = ""
    scope: str = SCOPE_BOOT

    @property
    def blocking(self) -> bool:
        return self.status == FAIL


@dataclass
class Preflight:
    checks: list[Check] = field(default_factory=list)
    # Logical asset name -> resolved path, for the caller that is about to boot.
    resolved: dict[str, Path] = field(default_factory=dict)

    @property
    def blockers(self) -> list[Check]:
        return [c for c in self.checks if c.blocking]

    @property
    def ok(self) -> bool:
        return not self.blockers

    def add(self, check: Check) -> None:
        self.checks.append(check)


def check_binary(binary: Path | None = None, *, require_fresh: bool = True) -> list[Check]:
    """Is there a built emulator, and was it built from the current sources?"""
    binary = binary or DEFAULT_BINARY
    if not binary.exists():
        return [Check("binary", FAIL, f"not built: {binary}",
                      "run `make build` in SheepShaver/ (first time also needs the one-time "
                      "./configure -- see docs/GETTING-STARTED.md#configure-and-build, or run `sheep doctor`)")]
    if not binary.stat().st_mode & 0o111:
        return [Check("binary", FAIL, f"not executable: {binary}", "chmod +x, or rebuild")]

    checks = [Check("binary", OK, str(binary))]
    if require_fresh and CHECK_BUILD_FRESH.exists():
        # check-build-fresh.sh: 0 = fresh, 1 = stale, 2 = missing, 3 =
        # external binary without a recognizable source tree. The last case
        # cannot be certified by this checkout's unrelated source mtimes.
        # Pass the binary we are actually checking; the script defaults to the standard path,
        # so a custom --binary used to be silently measured against the wrong file.
        proc = subprocess.run(["bash", str(CHECK_BUILD_FRESH)],
                              capture_output=True, text=True,
                              env={**os.environ, "NS_SLOT_BINARY": str(binary)})
        if proc.returncode == 1:
            # Keep EVERY line of the script's verdict, not just the first.
            #
            # Technical: check-build-fresh.sh names the triggering emulator source on
            # its first line and, when harness/tooling files are also newer, adds an
            # explicit "not the cause" note underneath. Truncating to `[0]` threw both
            # away and left the reader the bare word "stale".
            # Plain: an agent who had just edited a tools/*.py file read this refusal as
            # an accusation about that edit and went looking for a bug in the guard.
            # The refusal is correct -- a stale binary produces confident wrong results
            # -- so this makes it legible, not weaker.
            verdict = (proc.stdout or proc.stderr).strip()
            lines = verdict.splitlines()
            # The first line is already the check's `detail`; the remedy carries the
            # rest (the class line, the harness/tooling "not the cause" note, the
            # rebuild commands), which used to be discarded entirely.
            rest = "\n".join(lines[1:]).rstrip()
            checks.append(Check(
                "build-fresh", FAIL,
                lines[0] if lines else "sources are newer than the binary",
                (rest + "\n\n" if rest else "")
                + "run `make build` -- booting a stale binary produces false results.\n"
                  "This includes the ATA header inputs apm.py, ata_driver.py and "
                  "gen_ata_overlay.py. Other tooling and docs do not cause this refusal."))
        elif proc.returncode == 0:
            checks.append(Check("build-fresh", OK, "binary is newer than every source file"))
        elif proc.returncode == 3:
            checks.append(Check(
                "build-fresh", WARN,
                (proc.stdout or proc.stderr).strip(),
                "Use the binary's own build receipt or its source worktree to establish freshness."))
    return checks


def check_assets(names: list[str], *, deep: bool = False,
                 manifest_path: Path | None = None,
                 user_config_path: Path | None = None,
                 repo_assets_dir: Path | None = None) -> tuple[list[Check], dict[str, Path]]:
    """Resolve + identity-check the named assets."""
    checks: list[Check] = []
    resolved: dict[str, Path] = {}
    if not names:
        return checks, resolved

    try:
        results = assets_mod.resolve_all(names, deep=deep, manifest_path=manifest_path,
                                         user_config_path=user_config_path,
                                         repo_assets_dir=repo_assets_dir)
    except assets_mod.ManifestError as exc:
        return [Check("assets", FAIL, str(exc),
                      "fix SheepShaver/tools/assets.toml")], resolved

    for name, res in results.items():
        if res.ok:
            suffix = "" if res.md5_checked else " (size only; --deep to hash)"
            checks.append(Check(f"asset:{name}", OK, f"{res.path} [{res.source}]{suffix}"))
            resolved[name] = res.path
        elif res.found:
            checks.append(Check(f"asset:{name}", FAIL, "; ".join(res.problems),
                                res.describe_remedy()))
        elif res.spec.optional:
            # Absent + optional = fine. #357: the emulator extracts the Trampoline payload from
            # the configured ROM, so demanding a staged file would be reporting a requirement that
            # no longer exists.
            checks.append(Check(f"asset:{name}", WARN,
                                "not staged — the emulator will obtain it another way (optional)"))
        else:
            checks.append(Check(f"asset:{name}", FAIL, "not found", res.describe_remedy()))
    return checks, resolved


# Clean-room read-only host ATI extension diagnostic (WC-3a).
# Behavioral/contract inspiration (Tier 2, zero code copied): Ptolemy v1.0-gold
# (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
# product/InstallCore.swift, GPL-2.0-or-later):
#   - classicVersion ('vers' id=1) + disabled-extensions inspection contract.
# Implemented independently with zero image mutation and zero hdiutil attach.

_MEDIA_SUFFIXES = frozenset({".iso", ".dsk", ".img", ".toast", ".cdr", ".dmg"})


def _is_disk_media_asset(name: str, profile: ResolvedProfile) -> bool:
    return name.startswith("disk-") or bool(profile.ata_image and name == profile.ata_image)


def check_ati_extensions(image: Path) -> Check | None:
    """Read-only advisory check for ATI Graphics Accelerator ('vers' 1) in Extensions vs Disabled."""
    info = hfs_mod.check_ati_extension_status(image)
    if info.status in ("not_system_disk", "unreadable"):
        return None
    if info.status == "ok":
        ver = f" {info.version}" if info.version else ""
        return Check("ati-extension", OK, f"{image}: ATI Graphics Accelerator{ver} active ({info.location})")
    if info.status == "disabled":
        ver = f" {info.version}" if info.version else ""
        return Check(
            "ati-extension",
            WARN,
            f"{image}: ATI Graphics Accelerator{ver} is disabled ({info.location})",
            "Enable ATI Graphics Accelerator in Extensions Manager inside Mac OS 9 for hardware 3D acceleration.",
        )
    return Check(
        "ati-extension",
        WARN,
        f"{image}: ATI Graphics Accelerator is missing from {info.location or 'Extensions'}",
        "Install or restore ATI Graphics Accelerator in the guest Extensions folder for hardware 3D acceleration.",
    )


def _should_validate_media_bounds(name: str, path: Path, profile: ResolvedProfile,
                                  *, is_override: bool) -> bool:
    if not (name.startswith(("iso-", "disk-")) or (profile.ata_image and name == profile.ata_image)):
        return False
    if is_override or path.suffix.lower() in _MEDIA_SUFFIXES:
        return True
    try:
        return path.stat().st_size >= 1536
    except OSError:
        return True


def preflight_profile(profile: ResolvedProfile, *, binary: Path | None = None,
                      deep: bool = False, require_fresh: bool = True,
                      skip_ata_image: bool = False,
                      exclude_assets: set[str] | None = None,
                      asset_overrides: dict[str, Path] | None = None,
                      manifest_path: Path | None = None,
                      user_config_path: Path | None = None,
                      repo_assets_dir: Path | None = None) -> Preflight:
    """Everything that must hold before this profile is worth launching."""
    pf = Preflight()
    for c in check_binary(Path(binary) if binary else None, require_fresh=require_fresh):
        pf.add(c)

    excluded = exclude_assets or set()
    overrides = asset_overrides or {}
    wanted = [name for name in profile.assets if name not in excluded]
    if not skip_ata_image and profile.ata_image and profile.ata_image not in wanted:
        wanted.append(profile.ata_image)
    normal_wanted = [name for name in wanted if name not in overrides]

    asset_checks, resolved = check_assets(
        normal_wanted, deep=deep, manifest_path=manifest_path,
        user_config_path=user_config_path, repo_assets_dir=repo_assets_dir)
    for c in asset_checks:
        if c.status == OK and c.name.startswith("asset:"):
            aname = c.name.split(":", 1)[1]
            apath = resolved.get(aname)
            if apath is not None and _should_validate_media_bounds(
                    aname, apath, profile, is_override=False):
                ok, detail = hfs_mod.validate_image_bounds(apath)
                if not ok:
                    c.status = FAIL
                    c.detail = f"{apath}: {detail}"
                    c.remedy = "provide a complete, uncorrupted disk or optical image"
                    resolved.pop(aname, None)
                    apath = None
            if apath is not None and _is_disk_media_asset(aname, profile):
                ati_check = check_ati_extensions(apath)
                if ati_check is not None:
                    pf.add(ati_check)
        pf.add(c)
    for name, path in overrides.items():
        path = Path(path).expanduser().resolve()
        if not path.is_file():
            pf.add(Check(f"asset:{name}", FAIL, f"caller override is not a file: {path}"))
        else:
            if _should_validate_media_bounds(name, path, profile, is_override=True):
                ok, detail = hfs_mod.validate_image_bounds(path)
                if not ok:
                    pf.add(Check(f"asset:{name}", FAIL, f"{path}: {detail}",
                                 "provide a complete, uncorrupted disk or optical image"))
                    continue
            pf.add(Check(f"asset:{name}", OK,
                         f"{path} [caller media; filesystem structure validated]"))
            resolved[name] = path
            if _is_disk_media_asset(name, profile):
                ati_check = check_ati_extensions(path)
                if ati_check is not None:
                    pf.add(ati_check)
    pf.resolved = resolved

    # A profile that declares no assets is legal, but every HEAVY one needs the Trampoline
    # payload, so say so rather than silently passing. (All six committed profiles now declare
    # ASSETS=, so this fires only for a new or ad-hoc profile.)
    if not wanted:
        pf.add(Check("assets", WARN, "profile declares no ASSETS=",
                     "if this profile needs the Trampoline payload or boot media, add "
                     "ASSETS= / ATA_IMAGE= to it so a missing asset fails fast"))
    return pf
