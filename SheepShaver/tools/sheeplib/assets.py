"""Resolve the proprietary assets a boot needs, from one declaration (#355).

The manifest is SheepShaver/tools/assets.toml; see its header for the why. This module owns
the precedence rules and the identity checks, and nothing else in the tree should re-derive
an asset path.

Resolution order per asset (first hit wins):
  1. an env var from the asset's `env` list  — explicit override always wins
  2. repo-root assets/<filename>             — in-repo staging dir (binaries git-ignored)
  3. ~/.config/sheep/assets.toml [paths]     — per-machine overrides
  4. each entry in `legacy`                  — historical locations, kept working
  5. (`derive_from` assets only) the SheepStation ROM cache, then extraction from the
     `derive_from` asset (#2527)              — so `make e2e` needs only the 9.2.2 installer

Identity: `size` is checked whenever known (free). `md5` is checked only for assets at or
below defaults.md5_max_bytes, or for everything when deep=True — hashing a 671 MB ISO on
every doctor run is not free.
"""

from __future__ import annotations

import hashlib
import os
import re
import tomllib
from dataclasses import dataclass, field
from pathlib import Path

# .../SheepShaver/tools/sheeplib/assets.py -> repo root is three parents up from tools/
TOOLS_DIR = Path(__file__).resolve().parent.parent
SHEEPSHAVER_DIR = TOOLS_DIR.parent
REPO_ROOT = SHEEPSHAVER_DIR.parent
MANIFEST_PATH = TOOLS_DIR / "assets.toml"
REPO_ASSETS_DIR = REPO_ROOT / "assets"
USER_CONFIG_PATH = Path.home() / ".config" / "sheep" / "assets.toml"

# Where a resolution came from, in precedence order.
SOURCE_ENV = "env"
SOURCE_REPO = "repo-assets"
SOURCE_USER_CONFIG = "user-config"
SOURCE_LEGACY = "legacy"
# Derived sources (#2527). These are the words `sheep doctor` prints in its [source] column, so
# they are phrased for a reader, not as identifiers.
SOURCE_ROM_CACHE = "from ROM cache"
SOURCE_DERIVED_PREFIX = "derived from "

# Where SheepStation and `sheep rom-from-media` cache ROMs read from boot media, one file per
# image named <sha256>.rom (rom_media._cache). Duplicated rather than imported from rom_media
# because rom_media imports this module; a test pins the two equal.
DEFAULT_ROM_CACHE = Path.home() / "Library" / "Caches" / "SheepStation" / "roms"
# Hermetic override for the cache directory: tests, and a "fresh machine" live check that must
# exercise extraction rather than an existing cache entry.
ROM_CACHE_ENV = "NS_SHEEP_ROM_CACHE"
# Space/comma-separated asset names whose STAGED copies (repo assets/, user config, legacy) are
# ignored, so a maintainer machine can rehearse a fresh clone's resolution without moving or
# deleting files. Env overrides still win: they are explicit, and ignoring them would make the
# resolver disagree with the emulator about which file it loads.
IGNORE_STAGED_ENV = "NS_SHEEP_ASSETS_IGNORE_STAGED"
_SHA256_NAME = re.compile(r"^[0-9a-f]{64}$")


@dataclass(frozen=True)
class AssetSpec:
    """One asset's declaration, straight from assets.toml."""

    name: str
    role: str = ""
    filename: str = ""
    env: tuple[str, ...] = ()
    legacy: tuple[str, ...] = ()
    size: int | None = None
    md5: str | None = None
    acquire: str = ""
    # An optional asset's absence is informational, never a blocker: the emulator can obtain it
    # another way. `trampoline-elf` became optional in #357 (extracted from the ROM). A staged or
    # explicitly-overridden copy is still validated -- optional means "need not exist", never
    # "not checked".
    optional: bool = False
    # #2527: another asset this one can be extracted from when no copy is staged. Only ROMs that
    # rom_media admits for automatic media selection can be derived (rom-newworld-922 from
    # iso-922 today); a derived file is still identity-checked against this spec's size/md5.
    derive_from: str = ""
    # #2532: which readiness tier needs this asset. "supported" assets (the universal 9.2.2 path)
    # gate `sheep doctor`; every other declared asset is "advanced" (other ROMs/media, research and
    # maintainer disks) and is reported as optional, never as a boot blocker. Default advanced,
    # so a newly declared asset cannot silently start blocking newcomers.
    tier: str = "advanced"
    # Additional exact sibling assets admitted ONLY when passed via an explicit env override
    # (never via staged/legacy/cache/derive_from fallback). Keeps default universal v02.28
    # resolution unchanged while allowing explicit v02.28 sibling ROMs through shared profiles.
    override_assets: tuple[str, ...] = ()


TIER_SUPPORTED = "supported"
TIER_ADVANCED = "advanced"
TIERS = (TIER_SUPPORTED, TIER_ADVANCED)


@dataclass
class Resolution:
    """The outcome of resolving one asset."""

    spec: AssetSpec
    path: Path | None = None
    source: str = ""
    # Human-readable identity problems. Empty means "no problem found", which for a
    # not-checked hash means exactly that -- see `md5_checked`.
    problems: list[str] = field(default_factory=list)
    md5_checked: bool = False

    @property
    def name(self) -> str:
        return self.spec.name

    @property
    def found(self) -> bool:
        return self.path is not None

    @property
    def ok(self) -> bool:
        return self.found and not self.problems

    @property
    def stable_source(self) -> str:
        """`source`, with a fresh derivation folded into the ROM-cache class.

        A derivation publishes into the cache, so the very next resolution of the same asset is
        a cache hit. Evidence that is re-measured and compared (sheeplib.baseline) must not see
        "derived from iso-922" on one pass and "from ROM cache" on the next for the same bytes
        at the same path; `source` keeps the distinction for humans (sheep doctor)."""
        if self.source.startswith(SOURCE_DERIVED_PREFIX):
            return SOURCE_ROM_CACHE
        return self.source

    def describe_remedy(self) -> str:
        """What the operator should actually do about this asset."""
        if self.ok:
            return ""
        lines: list[str] = []
        if not self.found:
            lines.append(f"{self.name}: NOT FOUND ({self.spec.role})")
            # A set-but-missing env override lands here with an explanation; lead with it,
            # because "unset the variable or fix its path" is the actual fix.
            for p in self.problems:
                lines.append(f"  {p}")
            lines.append("  looked in, in order:")
            for var in self.spec.env:
                shown = os.environ.get(var)
                lines.append(f"    ${var}" + (f" = {shown} (set, but missing)" if shown else " (unset)"))
            staged = []
            if self.spec.filename:
                staged.append(str(REPO_ASSETS_DIR / self.spec.filename))
            staged.append(f"{USER_CONFIG_PATH} -> [paths] {self.name}")
            staged.extend(self.spec.legacy)
            skipped = (f" (skipped: ${IGNORE_STAGED_ENV})"
                       if self.name in ignored_staged() else "")
            lines.extend(f"    {s}{skipped}" for s in staged)
            if self.spec.derive_from:
                lines.append(f"    {rom_cache_dir()}/<sha256>.rom (ROM cache)")
                lines.append(f"    extraction from {self.spec.derive_from}")
            if self.spec.acquire:
                lines.append("  how to get it:")
                lines.extend(f"    {ln}" for ln in self.spec.acquire.strip().splitlines())
            if self.spec.derive_from:
                lines.append(f"  simplest fix: make {self.spec.derive_from} resolvable "
                             f"(`sheep resolve {self.spec.derive_from}` says where it looks); "
                             f"this ROM is then extracted from it and cached automatically")
            if self.spec.filename:
                verb = "or" if self.spec.derive_from else "then"
                lines.append(f"  {verb}: stage it as {REPO_ASSETS_DIR / self.spec.filename}")
        else:
            lines.append(f"{self.name}: WRONG FILE at {self.path}")
            lines.extend(f"  {p}" for p in self.problems)
            lines.append("  a wrong ROM surfaces at boot as [S2B-ROM-MISMATCH]; fix the file, not the guard")
        return "\n".join(lines)


class ManifestError(RuntimeError):
    """The manifest itself is broken (missing, unparseable, or malformed)."""


def _load_toml(path: Path) -> dict:
    with path.open("rb") as fh:
        return tomllib.load(fh)


def load_manifest(path: Path | None = None) -> tuple[dict[str, AssetSpec], int]:
    """Parse assets.toml -> ({name: AssetSpec}, md5_max_bytes)."""
    path = path or MANIFEST_PATH
    if not path.exists():
        raise ManifestError(f"asset manifest not found: {path}")
    try:
        raw = _load_toml(path)
    except tomllib.TOMLDecodeError as exc:
        raise ManifestError(f"asset manifest is not valid TOML ({path}): {exc}") from exc

    md5_max = int(raw.get("defaults", {}).get("md5_max_bytes", 0))
    specs: dict[str, AssetSpec] = {}
    for name, body in (raw.get("assets") or {}).items():
        if not isinstance(body, dict):
            raise ManifestError(f"asset '{name}' is not a table in {path}")
        specs[name] = AssetSpec(
            name=name,
            role=body.get("role", ""),
            filename=body.get("filename", ""),
            env=tuple(body.get("env", ())),
            legacy=tuple(body.get("legacy", ())),
            size=body.get("size"),
            md5=body.get("md5"),
            acquire=body.get("acquire", ""),
            optional=bool(body.get("optional", False)),
            derive_from=str(body.get("derive_from", "")),
            tier=str(body.get("tier", TIER_ADVANCED)),
            override_assets=tuple(body.get("override_assets", ())),
        )
    if not specs:
        raise ManifestError(f"asset manifest declares no [assets.*] entries: {path}")
    for spec in specs.values():
        if spec.tier not in TIERS:
            raise ManifestError(f"asset '{spec.name}' has unknown tier '{spec.tier}' "
                                f"(expected one of {', '.join(TIERS)}) in {path}")
        if spec.derive_from and spec.derive_from not in specs:
            raise ManifestError(f"asset '{spec.name}' derives from undeclared asset "
                                f"'{spec.derive_from}' in {path}")
        for alt in spec.override_assets:
            if alt not in specs:
                raise ManifestError(f"asset '{spec.name}' allows undeclared override asset "
                                    f"'{alt}' in {path}")
    return specs, md5_max


def load_user_paths(path: Path | None = None) -> dict[str, str]:
    """Per-machine overrides: ~/.config/sheep/assets.toml -> [paths] name = "/abs/path"."""
    path = path or USER_CONFIG_PATH
    if not path.exists():
        return {}
    try:
        raw = _load_toml(path)
    except tomllib.TOMLDecodeError as exc:
        raise ManifestError(f"user asset config is not valid TOML ({path}): {exc}") from exc
    return {str(k): str(v) for k, v in (raw.get("paths") or {}).items()}


def md5_of(path: Path, chunk: int = 1 << 20) -> str:
    h = hashlib.md5()
    with path.open("rb") as fh:
        while data := fh.read(chunk):
            h.update(data)
    return h.hexdigest()


def rom_cache_dir() -> Path:
    """The ROM cache this resolver reads (and extraction writes): $NS_SHEEP_ROM_CACHE or
    SheepStation's own cache directory."""
    val = os.environ.get(ROM_CACHE_ENV)
    return Path(val).expanduser() if val else DEFAULT_ROM_CACHE


def ignored_staged() -> frozenset[str]:
    """Asset names named in $NS_SHEEP_ASSETS_IGNORE_STAGED."""
    return frozenset(n for n in re.split(r"[\s,]+", os.environ.get(IGNORE_STAGED_ENV, "")) if n)


def _candidates(spec: AssetSpec, user_paths: dict[str, str],
                repo_assets_dir: Path) -> list[tuple[Path, str]]:
    """Every place this asset might live, in precedence order."""
    out: list[tuple[Path, str]] = []
    for var in spec.env:
        val = os.environ.get(var)
        if val:
            out.append((Path(val).expanduser(), SOURCE_ENV))
    if spec.name in ignored_staged():
        return out
    if spec.filename:
        out.append((repo_assets_dir / spec.filename, SOURCE_REPO))
    if spec.name in user_paths:
        out.append((Path(user_paths[spec.name]).expanduser(), SOURCE_USER_CONFIG))
    for cand in spec.legacy:
        out.append((Path(cand).expanduser(), SOURCE_LEGACY))
    return out


def _check_identity(spec: AssetSpec, path: Path, md5_max: int,
                    deep: bool) -> tuple[list[str], bool]:
    """Verify size and (conditionally) md5. Returns (problems, md5_was_checked)."""
    problems: list[str] = []
    try:
        actual_size = path.stat().st_size
    except OSError as exc:
        return [f"cannot stat: {exc}"], False

    if spec.size is not None and actual_size != spec.size:
        problems.append(f"size is {actual_size} B, expected {spec.size} B")
        # A size mismatch already proves it is the wrong file; hashing adds nothing
        # but seconds, and on a truncated file the hash is not the useful message.
        return problems, False

    md5_checked = False
    if spec.md5 and (deep or (md5_max and actual_size <= md5_max)):
        try:
            actual_md5 = md5_of(path)
        except OSError as exc:
            problems.append(f"cannot read for hashing: {exc}")
            return problems, False
        md5_checked = True
        if actual_md5 != spec.md5:
            problems.append(f"md5 is {actual_md5}, expected {spec.md5}")
    return problems, md5_checked


def resolve(name: str, *, specs: dict[str, AssetSpec] | None = None, md5_max: int | None = None,
            user_paths: dict[str, str] | None = None, repo_assets_dir: Path | None = None,
            deep: bool = False) -> Resolution:
    """Resolve one asset by logical name."""
    if specs is None or md5_max is None:
        loaded_specs, loaded_max = load_manifest()
        specs = specs if specs is not None else loaded_specs
        md5_max = md5_max if md5_max is not None else loaded_max
    if name not in specs:
        known = ", ".join(sorted(specs))
        raise ManifestError(f"unknown asset '{name}' (declared assets: {known})")

    spec = specs[name]
    if user_paths is None:
        user_paths = load_user_paths()
    repo_assets_dir = repo_assets_dir or REPO_ASSETS_DIR

    last_os_error: str | None = None
    for cand, source in _candidates(spec, user_paths, repo_assets_dir):
        try:
            is_file = cand.is_file()
        except OSError as exc:
            if source == SOURCE_ENV:
                var = next((v for v in spec.env if os.environ.get(v)
                            and Path(os.environ[v]).expanduser() == cand), "an env override")
                return Resolution(spec=spec, problems=[f"${var} cannot access {cand}: {exc}"])
            last_os_error = f"cannot access {cand}: {exc}"
            continue
        if is_file:
            problems, md5_checked = _check_identity(spec, cand, md5_max, deep)
            if problems and source == SOURCE_ENV and spec.override_assets:
                for alt_name in spec.override_assets:
                    alt_problems, alt_md5 = _check_identity(specs[alt_name], cand, md5_max, deep)
                    if not alt_problems:
                        problems, md5_checked = [], alt_md5
                        break
            return Resolution(spec=spec, path=cand, source=source,
                              problems=problems, md5_checked=md5_checked)
        if source == SOURCE_ENV:
            # An env override that is SET but points at nothing is an ERROR, not a reason to
            # fall through. For trampoline-elf the first env var is NS_M18_ASSET, which the
            # EMULATOR itself reads (trampoline_loader.h:37) — so if it is set and missing, the
            # boot hard-fails on that exact path ([S2B-ASSET-MISSING]). Silently reporting some
            # other copy as "ok" would make doctor disagree with reality.
            var = next((v for v in spec.env if os.environ.get(v)
                        and Path(os.environ[v]).expanduser() == cand), "an env override")
            return Resolution(spec=spec, problems=[
                f"${var} is set to {cand} but no such file exists — an explicit override is "
                f"not silently replaced by a fallback"])
    if spec.derive_from:
        return _resolve_derived(spec, specs=specs, md5_max=md5_max, user_paths=user_paths,
                                repo_assets_dir=repo_assets_dir, deep=deep)
    if last_os_error:
        return Resolution(spec=spec, problems=[last_os_error])
    return Resolution(spec=spec)


def _cache_hit(spec: AssetSpec, cache: Path) -> Path | None:
    """A ROM-cache entry that IS this asset: right size and md5, and a <sha256>.rom name that
    matches its bytes.

    Why all three: the cache directory is shared with SheepStation and holds every ROM it has
    read (other families, and at least one 512-byte non-ROM entry on the maintainer's machine).
    Size+md5 is the identity contract a staged file gets; the name check rejects a truncated or
    hand-copied entry that rom_media itself would refuse to reuse. Without a declared size and
    md5 nothing in the cache can be trusted, so nothing is returned.
    """
    if not (spec.size and spec.md5) or not cache.is_dir():
        return None
    for entry in sorted(cache.glob("*.rom")):
        try:
            if (entry.is_symlink() or not entry.is_file()
                    or not _SHA256_NAME.match(entry.stem)
                    or entry.stat().st_size != spec.size):
                continue
            data = entry.read_bytes()
        except OSError:
            continue
        if (hashlib.md5(data).hexdigest() == spec.md5
                and hashlib.sha256(data).hexdigest() == entry.stem):
            return entry
    return None


def _resolve_derived(spec: AssetSpec, *, specs: dict[str, AssetSpec], md5_max: int,
                     user_paths: dict[str, str], repo_assets_dir: Path,
                     deep: bool) -> Resolution:
    """#2527: no staged copy -- reuse the ROM cache, else extract from `derive_from`.

    Plain terms: a fresh clone with only the universal 9.2.2 installer can run `make e2e`, the
    same way SheepStation and bare `sheep boot` already could. The extraction is rom_media's
    (blessed System Folder only, exact admitted identity, atomic cache publication), restricted
    to THIS asset's identity so a different admitted ROM on the medium cannot stand in for it.
    It does NOT establish that the medium boots or that the pairing is supported; only that the
    bytes are exactly this asset's. Extraction writes one file, into the ROM cache.
    """
    cache = rom_cache_dir()
    hit = _cache_hit(spec, cache)
    if hit is not None:
        return Resolution(spec=spec, path=hit, source=SOURCE_ROM_CACHE, md5_checked=True)
    parent = resolve(spec.derive_from, specs=specs, md5_max=md5_max, user_paths=user_paths,
                     repo_assets_dir=repo_assets_dir, deep=deep)
    if not parent.ok:
        why = "; ".join(parent.problems) or "not found"
        return Resolution(spec=spec, problems=[
            f"no staged copy, no matching ROM cache entry in {cache}, and "
            f"{spec.derive_from} to derive it from is unusable: {why}"])
    from . import rom_media  # lazy: rom_media imports this module
    try:
        binding = rom_media.resolve(parent.path, cache, allowed_assets={spec.name})
    except rom_media.RomMediaError as exc:
        return Resolution(spec=spec, problems=[
            f"extraction from {spec.derive_from} ({parent.path}) failed: {exc}"])
    path = Path(binding["path"])
    problems, md5_checked = _check_identity(spec, path, md5_max, True)
    if binding.get("asset") != spec.name:  # allowed_assets already refuses; never trust silently
        problems.append(f"{spec.derive_from} carries {binding.get('asset')}, not {spec.name}")
    return Resolution(spec=spec, path=path, source=SOURCE_DERIVED_PREFIX + spec.derive_from,
                      problems=problems, md5_checked=md5_checked)


def resolve_all(names: list[str] | None = None, *, deep: bool = False,
                manifest_path: Path | None = None, user_config_path: Path | None = None,
                repo_assets_dir: Path | None = None) -> dict[str, Resolution]:
    """Resolve several assets (default: every declared one) sharing one manifest read."""
    specs, md5_max = load_manifest(manifest_path)
    user_paths = load_user_paths(user_config_path)
    wanted = names if names is not None else sorted(specs)
    return {
        name: resolve(name, specs=specs, md5_max=md5_max, user_paths=user_paths,
                      repo_assets_dir=repo_assets_dir, deep=deep)
        for name in wanted
    }


def gates_supported_path(spec: AssetSpec) -> bool:
    """True for an asset the supported Mac OS 9.2.2 path needs (the ones `sheep doctor` gates on).

    Same predicate as cmd_doctor's. It does NOT say an advanced asset is useless -- only that a
    newcomer on the supported path need not stage it."""
    return spec.tier == TIER_SUPPORTED and not spec.optional


# Directory names never worth descending into when looking for a ROM or disk image: Python and
# Node environments and build trees. Each can hold tens of thousands of files; none holds an
# asset someone staged by hand. Hidden directories (".git", ".venv", ...) are skipped as well.
_SCAN_SKIP_DIRS = frozenset({"node_modules", "__pycache__", "site-packages", "obj", "target"})


def find_size_candidates(specs: list[AssetSpec], dirs: list[Path], *, max_depth: int = 3,
                         budget_s: float = 30.0, per_asset: int = 8, progress=None,
                         clock=None) -> tuple[dict[str, list[Path]], bool]:
    """Files under `dirs` whose size equals a spec's pinned size, in ONE bounded walk (#2532).

    Why bounded: `sheep setup` used to rglob every search directory once per missing asset, with
    no depth or time limit. On the maintainer host /Users/Shared/macemu holds years of dumps, so
    a newcomer-shaped run took 389 s with no output (measured 2026-10-19), and setup looked hung.
    Now each directory is walked once for all wanted sizes, at most `max_depth` levels below it,
    hidden and known cache/build directories are skipped, and the whole search stops after
    `budget_s` seconds.

    What it does NOT establish: a size match is a candidate, not an identity -- the resolver's
    size/md5 check still runs on whatever gets linked. A file deeper than `max_depth`, or not
    reached before the budget ran out, is not offered; the second return value is True when the
    budget cut the search short, so the caller can say the search was incomplete.

    `progress(msg)` is called once per directory searched. Absent directories are skipped
    without a message: nothing is searched and no time is spent."""
    import time
    clock = clock or time.monotonic
    by_size: dict[int, list[str]] = {}
    for spec in specs:
        if spec.size is not None:
            by_size.setdefault(spec.size, []).append(spec.name)
    hits: dict[str, list[Path]] = {spec.name: [] for spec in specs}
    if not by_size:
        return hits, False
    deadline = clock() + budget_s
    for root in dirs:
        if not root.is_dir():
            continue
        if progress:
            progress(f"searching {root} (up to {max_depth} levels deep, {budget_s:.0f} s budget) ...")
        base_depth = len(root.parts)
        for cur, subdirs, files in os.walk(root, onerror=lambda _exc: None):
            if clock() > deadline:
                return hits, True
            depth = len(Path(cur).parts) - base_depth
            subdirs[:] = ([] if depth >= max_depth else
                          sorted(d for d in subdirs
                                 if not d.startswith(".") and d not in _SCAN_SKIP_DIRS))
            for fname in sorted(files):
                p = Path(cur) / fname
                try:
                    if not p.is_file():
                        continue
                    names = by_size.get(p.stat().st_size)
                except OSError:
                    continue
                for name in names or ():
                    if len(hits[name]) < per_asset:
                        hits[name].append(p)
    return hits, False
