"""Readiness facts for the classic e2e harness -- the "e2e" SCOPE of `sheep doctor`.

WHY THIS MODULE EXISTS: until now these checks lived in a SECOND tool, `SheepShaver/e2e/doctor.py`
(`make e2e-setup`). After the shared-facts unification the two tools could no longer disagree, but a
newcomer still had to know both existed and which covered what. There is now ONE entry point,
`sheep doctor`, and this module is where its e2e-scoped findings come from.

WHAT "SCOPE" MEANS: every `Check` produced here carries `scope="e2e"`, i.e. "needed only if you
intend to run `make e2e` / `make e2e-bench`". `sheep doctor` reports them but does NOT let them
decide its exit code -- that code answers "can this tree boot at all", the question it has always
answered, and a developer who never touches the e2e harness must not be told their tree is broken.
`make e2e-setup` runs the very same checks with `--require e2e`, where they DO gate, because there
the harness is precisely what is being set up.

The asset resolution here is the harness's OWN (`sse2e.config`), deliberately: `sheep doctor`'s
top-level asset lines check the pinned `assets.toml` manifest, while these are the harness's
`SheepShaver/e2e/assets/` slots. Different files answering different questions -- which is why both
appear, under different scopes, rather than one being folded into the other.

Every check here is PURE: it returns `Check` objects, prints nothing, mutates nothing. The one
thing that changes the machine -- linking a discovered asset into `assets/` -- is `link_asset()`,
which only `sheep doctor --fix` calls, only after an explicit answer from a human, and which never
overwrites a real file (see its docstring and `AssetSlotOccupied`).
"""

from __future__ import annotations

import os
import shutil
import sys
from pathlib import Path

from .preflight import FAIL, OK, WARN, Check

TOOLS_DIR = Path(__file__).resolve().parent.parent
SHEEPSHAVER_DIR = TOOLS_DIR.parent
E2E_DIR = SHEEPSHAVER_DIR / "e2e"
VENV_PYTHON = E2E_DIR / ".venv" / "bin" / "python"

SCOPE = "e2e"

# Where an asset a developer already downloaded plausibly lives. Same list the old
# `e2e/doctor.py` scanned, so `--fix` finds exactly what `make e2e-setup` used to find.
CANDIDATE_DIRS: tuple[Path, ...] = (
    Path("/Users/Shared/macemu"),
    Path.home() / "Downloads",
    Path.home() / "Documents",
)

# The harness-slot kinds `make e2e-setup` FAILs without. EMPTY since #2527, deliberately: `make e2e`
# boots the supported Mac OS 9.2.2 lifecycle (profile newworld-e2e-v0228), whose inputs are the
# pinned assets.toml entries in PRODUCT_E2E_ASSETS below, not these slots. The classic slots
# (rom = ROM 1.1, iso = Mac OS 8.6, disk = the Speedometer disk) are read only by the OPTIONAL
# `make e2e-oldworld` / `make e2e-bench`, so an absent one is WARN: "that tier cannot run here".
# Plain terms: a newcomer with only the 9.2.2 installer must be able to finish `make e2e-setup`.
# What this does NOT relax: `check_product_assets` still FAILs when the 9.2.2 inputs are missing,
# so emptying this tuple does not let setup report READY for a tree that cannot run `make e2e`.
# appsdisk / finderdisk were always opt-in (empty legacy default in `sse2e.config`).
REQUIRED_ASSET_KINDS: tuple[str, ...] = ()
# The tiers each classic slot serves, for the WARN text (so the reader knows what they lose).
CLASSIC_SLOT_TIERS = {
    "rom": "`make e2e-oldworld` / `make e2e-bench`",
    "iso": "`make e2e-oldworld`",
    "disk": "`make e2e-bench` (and `make e2e-oldworld` with NS_E2E_MEDIUM=disk)",
}

# The pinned assets.toml inputs of `make e2e` (SheepShaver/Makefile `e2e:` -> run_newworld.py
# --profile newworld-e2e-v0228; that profile's ASSETS= line). A test pins this tuple to the
# profile so the two cannot drift. rom-newworld-922 needs no file: assets.py derives it from
# iso-922 via the ROM cache (#2527), so in practice the user supplies one asset.
PRODUCT_E2E_PROFILE = "newworld-e2e-v0228"
PRODUCT_E2E_ASSETS = ("rom-newworld-922", "iso-922")

# The floor under "is this actually an asset?". Every slot here holds a ROM (megabytes), an ISO
# (hundreds of megabytes) or a disk image (gigabytes); nothing real is smaller than this. It exists
# because `.exists()` standing in for identity is how a directory or a 0-byte placeholder came to
# render as a green tick -- the same class as the `Path("")`-is-`Path(".")` bug fixed above.
MIN_ASSET_BYTES = 64 * 1024


class AssetSlotOccupied(RuntimeError):
    """Something that is NOT one of our symlinks already sits in the destination slot.

    Raised instead of unlinking it: these slots hold multi-GB disk images, and a copy (not a
    symlink) is a documented, supported way to stage one (`sse2e/config.py`). `sheep setup` backs
    the user's prefs up before touching them; a several-gigabyte image the user cannot re-download
    deserves at least that much care, so we refuse and say what to do.
    """


def _sse2e():
    """Import the harness's own modules, or (None, None) if the e2e tree is unavailable.

    `sse2e.config` and `sse2e.bench_export` are stdlib-only, so this works under the system
    python3 that runs `tools/sheep` -- no e2e venv required to REPORT on the e2e venv.
    """
    if str(E2E_DIR) not in sys.path:
        sys.path.insert(0, str(E2E_DIR))
    try:
        from sse2e import bench_export, config
    except ImportError:  # pragma: no cover - only if the e2e tree is absent/broken
        return None, None
    return config, bench_export


def _check(name: str, status: str, detail: str = "", remedy: str = "") -> Check:
    return Check(name, status, detail, remedy, scope=SCOPE)


def check_venv() -> Check:
    """The harness runs under its own venv (pytest/Pillow/imagehash); `make e2e` bootstraps it."""
    if VENV_PYTHON.exists():
        return _check("e2e-venv", OK, "e2e/.venv ready")
    return _check("e2e-venv", FAIL, "e2e/.venv missing — the harness cannot start",
                  "from SheepShaver/, run `make e2e` (it creates the venv, then boots 9.2.2); "
                  "`make e2e-setup` and `make test-all-offline` also create it. None of them "
                  "needs the OldWorld assets any more (#2527)")


def check_hfsutils() -> Check:
    """Optional: hfsutils enables benchmark-history export (Cmd-T report extraction).

    Never FAILs even under `--require e2e`: the smoke and the benchmark both still run, they just
    save no history.
    """
    _, bench_export = _sse2e()
    if bench_export is None:
        return _check("e2e-hfsutils", WARN, "cannot check (e2e tree not importable)")
    if bench_export.hfsutils_available():
        return _check("e2e-hfsutils", OK, "present — benchmark history export enabled")
    return _check("e2e-hfsutils", WARN, "missing — benchmark history export disabled",
                  "brew install hfsutils")


def asset_problem(path: Path) -> str | None:
    """Why `path` cannot be the asset it claims to be, or None if it plausibly is one.

    Deliberately identity-ish rather than existence-only, matching what `sheep setup` already does
    for the pinned manifest ("candidates matching the expected size"). These slots have no pinned
    size, so the test is the weakest one that still cannot be satisfied by a directory, a broken
    symlink, or an empty placeholder.
    """
    if path.is_dir():
        return "is a directory, not an image"
    if not path.is_file():
        return "is not a regular file"
    try:
        size = path.stat().st_size
    except OSError as exc:  # pragma: no cover - unreadable file
        return f"cannot be read ({exc.strerror})"
    if size < MIN_ASSET_BYTES:
        return f"is only {size} bytes — smaller than any real ROM/ISO/disk image"
    return None


def asset_candidates(glob: str) -> list[Path]:
    """Files matching `glob` in the usual places, de-duplicated, order preserved.

    Only files that pass `asset_problem` are offered: `--fix` links what it lists, and linking a
    directory or a 0-byte file would then be reported back as a green tick.
    """
    seen: set[Path] = set()
    out: list[Path] = []
    for d in CANDIDATE_DIRS:
        if not d.is_dir():
            continue
        for f in sorted(d.glob(glob)):
            if f not in seen and asset_problem(f) is None:
                seen.add(f)
                out.append(f)
    return out


def asset_slots() -> list[tuple[str, str, str, str]]:
    """(kind, env var, conventional filename, glob) for every harness asset slot."""
    config, _ = _sse2e()
    if config is None:
        return []
    return [(kind, env, name, glob) for kind, (env, name, glob, _legacy) in config._SPECS.items()]


def resolve_raw(kind: str) -> tuple[Path | None, str | None]:
    """(path, problem) for `kind`: what the harness would use, and why it is unusable.

    `path` is None when nothing is configured at all; `problem` is None when the path is usable.
    A configured-but-bogus path (a directory, an empty placeholder) yields BOTH, so the report can
    say "this is what you staged and here is what is wrong with it" instead of "not found".
    """
    config, _ = _sse2e()
    if config is None:
        return None, None
    # `_resolve_one` returns "" for the opt-in kinds when nothing is configured. Do NOT feed that
    # to Path(): Path("") is Path("."), whose .exists() is True -- which is exactly how the old
    # e2e/doctor.py came to report `appsdisk asset  .` as a green tick.
    raw = config._resolve_one(kind)
    if not raw:
        return None, None
    path = Path(raw)
    if not path.exists():
        return None, None
    return path, asset_problem(path)


def resolve_asset(kind: str) -> Path | None:
    """The path the harness itself would use for `kind`, or None if it resolves to nothing usable."""
    path, problem = resolve_raw(kind)
    return path if path is not None and problem is None else None


def check_assets() -> list[Check]:
    """One check per harness asset slot, resolved exactly as the harness resolves it."""
    config, _ = _sse2e()
    if config is None:
        return [_check("e2e-assets", WARN, "cannot check (e2e tree not importable)")]

    out: list[Check] = []
    for kind, env, name, _glob in asset_slots():
        path, problem = resolve_raw(kind)
        if path is not None and problem is None:
            shown = str(path)
            if path.is_symlink():
                shown = f"{path} -> {path.readlink()}"
            out.append(_check(f"e2e-asset:{kind}", OK, shown))
            continue
        remedy = (f"place the file at {config.ASSETS_DIR}/{name} (a symlink is fine) or set ${env}; "
                  f"`sheep doctor --fix` offers to link one it finds. "
                  f"See {config.ASSETS_DIR}/README.md.")
        if path is not None:
            # Configured, present, and still not an asset. Say WHICH path, because when $ENV wins
            # the resolution the file in assets/ is not the one being complained about.
            detail = f"{path} {problem}"
            if os.environ.get(env):
                detail += f" (resolved from ${env})"
                remedy = (f"${env} is set to {path} — unset it, or point it at a real image. "
                          f"Until it is unset it wins over {config.ASSETS_DIR}/{name}, so "
                          f"staging a file there cannot help.")
        elif os.environ.get(env):
            # THE stale-override case: the check fails because $ENV points somewhere gone, and no
            # amount of linking into assets/ can fix it -- the env var still wins. Say that.
            detail = f"${env} points at {os.environ[env]}, which does not exist"
            remedy = (f"unset ${env} (then assets/{name} is used), or point it at a real image. "
                      f"While it is set it wins over {config.ASSETS_DIR}/{name}.")
        else:
            detail = f"not found (looked at ${env}, assets/{name}, legacy default)"
        if kind in REQUIRED_ASSET_KINDS:
            out.append(_check(f"e2e-asset:{kind}", FAIL, detail, remedy))
        else:
            if kind in CLASSIC_SLOT_TIERS:
                consequence = (f"optional: only {CLASSIC_SLOT_TIERS[kind]} needs it; "
                               f"`make e2e` does not")
            else:
                consequence = f"scenarios needing the {kind} cannot run (opt-in)"
            out.append(_check(f"e2e-asset:{kind}", WARN,
                              f"{detail} — {consequence}"
                              if path is not None or os.environ.get(env) else
                              f"not staged — {consequence}",
                              remedy))
    return out


def check_product_assets(resolve_all=None) -> list[Check]:
    """`make e2e`'s own inputs (PRODUCT_E2E_ASSETS), resolved exactly as the boot resolves them.

    FAIL when one does not resolve: this is what keeps `make e2e-setup` honest now that the
    classic slots are optional. The detail names the source, so a derived ROM reads
    `[derived from iso-922]` / `[from ROM cache]` rather than looking like a staged file.
    `resolve_all` is injectable for tests; by default it is the real resolver (which may extract
    the ROM from the installer into the ROM cache -- the same write `make e2e` would do).
    """
    from . import assets as assets_mod
    if resolve_all is None:
        resolve_all = assets_mod.resolve_all
    try:
        results = resolve_all(names=list(PRODUCT_E2E_ASSETS))
    except assets_mod.ManifestError as exc:
        return [_check("e2e-product-assets", FAIL, str(exc),
                       "fix SheepShaver/tools/assets.toml (it failed to parse)")]
    out: list[Check] = []
    for name in PRODUCT_E2E_ASSETS:
        res = results[name]
        if res.ok:
            out.append(_check(f"e2e-product-asset:{name}", OK, f"{res.path} [{res.source}]"))
        else:
            detail = "; ".join(res.problems) if res.problems else "not found"
            out.append(_check(f"e2e-product-asset:{name}", FAIL,
                              f"{detail} — `make e2e` ({PRODUCT_E2E_PROFILE}) cannot boot",
                              res.describe_remedy()))
    return out


# The make targets that boot with native NVRAM on by default and so need the release creator.
# Each lists $(NS_NVRAM_CREATOR_PREREQ) in SheepShaver/Makefile or SheepShaver/mk/e2e.mk; a test pins this tuple to those
# files so they cannot drift. `make e2e-nvram` is not here: it builds the creator itself and
# fails hard without it, so it is never silently UNMEASURED.
NATIVE_NVRAM_LANES = (
    "e2e", "e2e-newworld", "e2e-audio-922", "e2e-sound-panel-922", "e2e-simpletext-922",
    "e2e-clipboard-922", "e2e-net-fetch-922", "e2e-ati-video", "e2e-ati-pixel-witness",
    "e2e-isa-conformance",
    "e2e-newworld-native-install", "e2e-installed-target",
    "e2e-hilite-persistence", "e2e-newworld-coherent-vmon", "e2e-newworld-photoshop",
)
# What `make nvram-creator` runs (pnpm vite:build, then a release cargo build) and the commands
# that build it from a fresh worktree, where SheepStation/node_modules does not exist yet.
CREATOR_BUILD_TOOLS = ("pnpm", "cargo")
CREATOR_BUILD_COMMANDS = ("(cd SheepStation && pnpm install --frozen-lockfile)",
                          "make -C SheepShaver nvram-creator")


def _native_nvram():
    """`sse2e.native_nvram`, whose module scope is stdlib-only (no e2e venv needed)."""
    if str(E2E_DIR) not in sys.path:
        sys.path.insert(0, str(E2E_DIR))
    try:
        from sse2e import native_nvram
    except ImportError:  # pragma: no cover - only if the e2e tree is absent/broken
        return None
    return native_nvram


def missing_creator_tools() -> list[str]:
    """Which of pnpm / cargo (what `make nvram-creator` runs) are not on PATH."""
    return [tool for tool in CREATOR_BUILD_TOOLS if shutil.which(tool) is None]


def check_nvram_creator() -> Check:
    """Is the native NVRAM creator that the 9.2.2 lanes need present and fresh?

    Technical: the lanes in NATIVE_NVRAM_LANES default to NATIVE_NVRAM=on and re-run under
    `silicon-sheep --nvram-exec`. `sse2e.native_nvram.creator_state()` is the freshness rule
    they refuse on, and this check calls that same function rather than restating it, so a
    doctor OK and a lane refusal cannot disagree about the same binary. FAIL in the e2e scope:
    plain `sheep doctor` reports it without gating; `make e2e-setup` (`--require e2e`) gates.

    Plain terms: on 2026-11-28 a fresh worktree ran `make e2e-simpletext-922` twice and got
    UNMEASURED both times because nothing had built the creator, and nothing said so up front.
    This line says so before the first boot.

    Not established: that the creator BUILDS, or that any lane will PASS. It reads the binary's
    presence and mtime only. NATIVE_NVRAM=off in the environment (what `make e2e-setup
    NATIVE_NVRAM=off` passes) downgrades a problem to WARN, because those lanes then skip the
    creator; the lanes themselves are unchanged and still refuse on their own.
    """
    native_nvram = _native_nvram()
    if native_nvram is None:
        return _check("nvram-creator", WARN, "cannot check (e2e tree not importable)")
    state = native_nvram.creator_state()
    if state.problem is None:
        how = (f" (from ${native_nvram.CREATOR_ENV}; freshness not checked)" if state.overridden
               else " (newer than its Rust sources)")
        return _check("nvram-creator", OK, f"{state.path}{how}")
    lanes = ", ".join(NATIVE_NVRAM_LANES)
    consequence = (f"the native-NVRAM lanes (make {lanes}) report UNMEASURED, never PASS; "
                   f"NATIVE_NVRAM=off runs them on the legacy wire-off path instead")
    build = f"`{CREATOR_BUILD_COMMANDS[0]} && {CREATOR_BUILD_COMMANDS[1]}`"
    missing_tools = missing_creator_tools()
    if missing_tools:
        remedy = (f"{' and '.join(missing_tools)} not on PATH, so the creator cannot be built "
                  f"here. Install Rust with rustup (cargo) and Node 26 + corepack for pnpm "
                  f"(docs/GETTING-STARTED.md#toolchain), then run {build} from the repository "
                  f"root.\nUntil then {consequence}.")
    else:
        remedy = (f"from the repository root run {build}; `make e2e-setup` and "
                  f"`sheep doctor --fix` do this for you.\nUntil then {consequence}.")
    detail = state.message()
    if missing_tools:
        detail += f"; cannot build it here ({', '.join(missing_tools)} missing)"
    if os.environ.get("NATIVE_NVRAM") == "off":
        return _check("nvram-creator", WARN, detail + " — not needed: NATIVE_NVRAM=off", remedy)
    return _check("nvram-creator", FAIL, detail, remedy)


def all_checks() -> list[Check]:
    """Every e2e-scoped finding, in report order."""
    return [check_venv(), *check_product_assets(), check_nvram_creator(), *check_assets(),
            check_hfsutils()]


def link_asset(kind: str, source: Path) -> Path:
    """Symlink `source` into the harness's assets/ slot for `kind`. THE ONLY mutating function
    here, and `sheep doctor --fix` calls it only after a human picks a candidate.

    It NEVER destroys data: it replaces a symlink (ours to re-point) or writes where nothing
    exists, and refuses anything else with `AssetSlotOccupied`. The previous unconditional
    `unlink()` would delete a real multi-GB image the user had copied in -- reachable from a
    stale `$NS_E2E_*` override, which makes the check FAIL while the local file is perfectly
    good, and which the link then cannot fix anyway because the env var still wins resolution.
    """
    config, _ = _sse2e()
    if config is None:
        raise RuntimeError("the e2e tree is not importable — cannot link an asset")
    problem = asset_problem(Path(source))
    if problem is not None:
        raise ValueError(f"{source} {problem} — refusing to link it as the {kind} asset")
    name = config._SPECS[kind][1]
    dst = Path(config.ASSETS_DIR) / name
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.is_symlink():
        dst.unlink()  # ours to re-point: a symlink holds no data
    elif dst.is_dir():
        raise AssetSlotOccupied(
            f"{dst} is a DIRECTORY — refusing to touch it. Move it aside yourself, then re-run.")
    elif dst.exists():
        raise AssetSlotOccupied(
            f"{dst} already exists and is a real file, not a symlink — refusing to replace it "
            f"(these slots hold multi-GB images and a copy is a supported way to stage one). "
            f"If it is stale, move or delete it yourself, then re-run.")
    dst.symlink_to(source)
    return dst
