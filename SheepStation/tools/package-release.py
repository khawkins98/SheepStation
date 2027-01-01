#!/usr/bin/env python3
"""package-release.py -- build a SheepStation.app that carries its own SheepShaver (#2529).

    python3 tools/package-release.py                  # stage, build, seal, verify
    python3 tools/package-release.py --stage-only     # stage the engine, print the overlay
    python3 tools/package-release.py --verify APP     # check an existing .app only
    (also `pnpm build:release`)

WHY THIS EXISTS. A downloaded SheepStation showed **First, find the emulator** and asked a newcomer
to install Xcode tools, Homebrew, Rust, Node and pnpm and build SheepShaver from source. The
maintainer decision on #2529 is to bundle the engine and use it by default. The app already looks
at `Contents/MacOS/SheepShaver` before anything else (`emulator_locator.rs`), so this script's job
is to put a working copy there:

  1. copy the built emulator (default `SheepShaver/src/Unix/SheepShaver`) into a staging dir;
  2. walk its non-system dylib closure (SDL3, vde and what those pull in -- read
     from `otool -L`, never from a hard-coded list, so a new link dependency cannot be missed);
  3. copy each dylib to `Frameworks/` and rewrite every reference to
     `@executable_path/../Frameworks/<name>`, so nothing points into `/opt/homebrew` any more;
  4. ad-hoc sign each rewritten file (arm64 refuses to exec a Mach-O whose signature the
     rewrite invalidated), then hand the staged files to `tauri build` through a config overlay
     (`bundle.macOS.files`), with the release floor pinned to macOS 26.2;
  5. copy each bundled library's upstream licence text, plus NewSheep's own GPL, into
     `Contents/Resources/Licenses/` with a README.txt index, refusing to package a library
     whose licence text it cannot find (`stage_licences`);
  6. move the result OUT of `target/release/bundle/macos/`, add the notices for SheepStation's
     own Rust crates and bundled npm packages (#2549, `install_app_dependency_notices`), re-seal
     it ad hoc, and verify it (including that every bundled dylib, crate and npm package has a
     notice named in the licence index).

Why step 5 moves the app: `pnpm build` writes the same path and the e2e runners launch that
development app expecting it to find the checkout's emulator. Leaving a bundled engine there
would silently make every later e2e run test a stale copy instead of the fresh build.

WHAT THIS DOES NOT DO. It does not Developer-ID sign or notarise: that needs the maintainer's
Apple credentials, hardened-runtime entitlements for the JIT (allow-jit) and a decision on the signing identity. An ad-hoc-signed app runs on the machine that
built it and on any Mac where the user clears quarantine; Gatekeeper rejects it when downloaded.
It does not make the app run on macOS older than the dylibs it bundles: the Homebrew bottles set
`minos`; dependencies newer than the release floor are refused rather than relabelled.
"""

from __future__ import annotations

import argparse
import importlib.util
import json
import os
import plistlib
import re
import shutil
import subprocess
import sys
from dataclasses import dataclass, field
from pathlib import Path, PurePosixPath
from typing import Callable, Mapping

APP_ROOT = Path(__file__).resolve().parents[1]
REPO_ROOT = APP_ROOT.parent
for _tools_path in (APP_ROOT / "tools", REPO_ROOT / "SheepShaver" / "tools"):
    if str(_tools_path) not in sys.path:
        sys.path.insert(0, str(_tools_path))
DEFAULT_EMULATOR = REPO_ROOT / "SheepShaver" / "src" / "Unix" / "SheepShaver"
TAURI_DIR = APP_ROOT / "src-tauri"
DEFAULT_STAGE = TAURI_DIR / "target" / "release-emulator"
TAURI_APP = TAURI_DIR / "target" / "release" / "bundle" / "macos" / "SheepStation.app"
DEFAULT_OUT = TAURI_DIR / "target" / "release" / "bundle" / "release-app"
BINARY_NAME = "SheepShaver"
UNAR_NAME = "unar"
HELPER_APP_NAME = "SheepStation Machine.app"
HELPER_BUNDLE_REL = f"Helpers/{HELPER_APP_NAME}"
HELPER_CONTENTS_REL = f"{HELPER_BUNDLE_REL}/Contents"
HELPER_BINARY_REL = f"{HELPER_CONTENTS_REL}/MacOS/{BINARY_NAME}"
HELPER_FRAMEWORKS_REL = f"{HELPER_CONTENTS_REL}/Frameworks"
HELPER_RESOURCES_REL = f"{HELPER_CONTENTS_REL}/Resources"
HELPER_PLIST_REL = f"{HELPER_CONTENTS_REL}/Info.plist"
HELPER_BUNDLE_ID = "com.allaboutken.sheepstation.machine"
HELPER_DISPLAY_NAME = "SheepStation Machine"
HELPER_ICON_SOURCE = TAURI_DIR / "icons" / "icon.icns"
HELPER_ENTITLEMENTS = REPO_ROOT / "SheepShaver" / "src" / "MacOSX" / "SheepShaver.entitlements"
WEBVIEW_HELPER_NAME = "sheepstation-web-helper"
WEBVIEW_HELPER_REL = f"{HELPER_CONTENTS_REL}/MacOS/{WEBVIEW_HELPER_NAME}"
WEBVIEW_HELPER_ENTITLEMENTS = REPO_ROOT / "SheepShaver" / "src" / "webview_helper.entitlements"
HYBRID_WORKER_NAME = "sheepstation-hybrid-worker"
HYBRID_WORKER_REL = f"{HELPER_CONTENTS_REL}/MacOS/{HYBRID_WORKER_NAME}"
HYBRID_WORKER_SB_NAME = "hybrid_worker.sb"
HYBRID_WORKER_SB_REL = f"{HELPER_RESOURCES_REL}/{HYBRID_WORKER_SB_NAME}"
HYBRID_WORKER_ENTITLEMENTS = REPO_ROOT / "SheepShaver" / "src" / "hybrid_worker.entitlements"
OUTER_ENTITLEMENTS = TAURI_DIR / "SheepStation.entitlements"
JIT_ENTITLEMENT_KEY = "com.apple.security.cs.allow-jit"
HYPERVISOR_ENTITLEMENT_KEY = "com.apple.security.hypervisor"
DISALLOWED_JIT_ENTITLEMENT_KEY = "com.apple.security.cs.allow-unsigned-executable-memory"
AUDIO_INPUT_ENTITLEMENT_KEY = "com.apple.security.device.audio-input"
CAMERA_ENTITLEMENT_KEY = "com.apple.security.device.camera"
MEDIA_ENTITLEMENT_KEYS = (AUDIO_INPUT_ENTITLEMENT_KEY, CAMERA_ENTITLEMENT_KEY)


@dataclass(frozen=True)
class HostServiceHelperSpec:
    binary_name: str
    bundle_rel: str
    verify_label: str
    entitlements: Path
    required_entitlements: tuple[str, ...] = (JIT_ENTITLEMENT_KEY,)
    forbidden_entitlements: tuple[str, ...] = (
        DISALLOWED_JIT_ENTITLEMENT_KEY,
        HYPERVISOR_ENTITLEMENT_KEY,
        *MEDIA_ENTITLEMENT_KEYS,
    )
    required_sibling_files: tuple[str, ...] = ()


HOST_SERVICE_HELPERS: tuple[HostServiceHelperSpec, ...] = (
    HostServiceHelperSpec(
        binary_name=WEBVIEW_HELPER_NAME,
        bundle_rel=WEBVIEW_HELPER_REL,
        verify_label="webview-helper",
        entitlements=WEBVIEW_HELPER_ENTITLEMENTS,
    ),
    HostServiceHelperSpec(
        binary_name=HYBRID_WORKER_NAME,
        bundle_rel=HYBRID_WORKER_REL,
        verify_label="hybrid-worker",
        entitlements=HYBRID_WORKER_ENTITLEMENTS,
        required_sibling_files=(HYBRID_WORKER_SB_NAME,),
    ),
)
MICROPHONE_USAGE_DESCRIPTION = "SheepStation uses your microphone when you enable microphone capture for a classic Mac."
CAMERA_USAGE_DESCRIPTION = "SheepStation uses your camera when you enable camera capture for a classic Mac."
FRAMEWORK_REF = "@executable_path/../Frameworks/"
# Alpha.1 compatibility: a newer build host must not raise the release floor.
RELEASE_MACOS_TARGET = "26.2"
CELLAR_OVERRIDE_ENV = "NS_RELEASE_CELLAR_OVERRIDE"
HOMEBREW_PLACEHOLDER_PREFIX = "@@HOMEBREW_"
FORBIDDEN_BUNDLE_PREFIXES = ("/opt/homebrew", "/usr/local")
POURED_HOMEBREW_PREFIX_RE = re.compile(
    r"^/(?:opt/homebrew|usr/local)/(?:opt/([^/]+)/(.+)|Cellar/([^/]+)/[^/]+/(.+))$"
)

# Libraries every Mac has. Anything else is ours to ship.
SYSTEM_PREFIXES = ("/usr/lib/", "/System/")


class PackagingError(RuntimeError):
    pass


def find_unar(override: Path | None = None) -> Path:
    """Locate Homebrew/build-host `unar` executable to bundle in Contents/MacOS/unar."""
    if override is not None:
        candidate = Path(override)
        if candidate.is_file() and os.access(candidate, os.X_OK):
            return candidate
        raise PackagingError(f"no executable unar at {candidate}; install via `brew install unar` or pass --unar PATH")
    for raw in [shutil.which(UNAR_NAME), f"/opt/homebrew/bin/{UNAR_NAME}", f"/usr/local/bin/{UNAR_NAME}"]:
        if raw:
            candidate = Path(raw)
            if candidate.is_file() and os.access(candidate, os.X_OK):
                return candidate
    raise PackagingError("no unar binary found; install it with `brew install unar` or pass --unar PATH")


# The string `ns_newsheep_engine_marker` puts in every NewSheep build
# (SheepShaver/src/Unix/user_strings_unix.cpp); the app looks for the same prefix
# (core/src/engine_identity.rs). Refusing to bundle a binary without it means a release app
# can never warn about its own built-in engine.
ENGINE_MARKER = b"NewSheep-Engine-Marker/"


def has_engine_marker(path: Path) -> bool:
    return ENGINE_MARKER in path.read_bytes()


def is_system(path: str) -> bool:
    return path.startswith(SYSTEM_PREFIXES)


def parse_otool_deps(text: str, own_id: str | None = None) -> list[str]:
    """Dependencies from `otool -L` output, minus the file's own install id (for dylibs)."""
    deps = []
    for line in text.splitlines()[1:]:
        match = re.match(r"\s+(\S.*?) \(compatibility version", line)
        if match and match.group(1) != own_id:
            deps.append(match.group(1))
    return deps


def parse_otool_id(text: str) -> str | None:
    """The install id from `otool -D` output (absent for executables)."""
    lines = [line.strip() for line in text.splitlines()[1:] if line.strip()]
    return lines[0] if lines else None


def parse_rpaths(text: str) -> list[str]:
    """LC_RPATH entries from `otool -l` output."""
    return re.findall(r"cmd LC_RPATH\n\s+cmdsize \d+\n\s+path (\S+)", text)


def parse_minos(text: str) -> str | None:
    """The deployment target from `otool -l` (LC_BUILD_VERSION minos, or LC_VERSION_MIN_MACOSX)."""
    match = re.search(r"cmd LC_BUILD_VERSION\n(?:.*\n){0,3}?\s+minos (\S+)", text)
    if match:
        return match.group(1)
    match = re.search(r"cmd LC_VERSION_MIN_MACOSX\n\s+cmdsize \d+\n\s+version (\S+)", text)
    return match.group(1) if match else None


def version_key(version: str) -> tuple[int, ...]:
    parts = tuple(int(part) for part in version.split(".") if part.isdigit())
    return parts + (0,) * max(0, 3 - len(parts))


def run(argv: list[str], **kwargs) -> str:
    proc = subprocess.run(argv, capture_output=True, text=True, **kwargs)
    if proc.returncode != 0:
        raise PackagingError(f"{' '.join(argv)} failed ({proc.returncode}): {proc.stderr.strip()}")
    return proc.stdout


@dataclass
class MachO:
    deps: list[str]
    own_id: str | None
    rpaths: list[str]
    minos: str | None


def inspect(path: Path) -> MachO:
    own_id = parse_otool_id(run(["otool", "-D", str(path)]))
    load_commands = run(["otool", "-l", str(path)])
    return MachO(
        deps=parse_otool_deps(run(["otool", "-L", str(path)]), own_id),
        own_id=own_id,
        rpaths=parse_rpaths(load_commands),
        minos=parse_minos(load_commands),
    )


def validate_cellar_override(path: Path) -> Path:
    """Validate that a cellar override is an existing directory named `Cellar`.

    WHY: `keg_of()` identifies a dylib's Homebrew keg by scanning ancestors for `Cellar`.
    A directory with another name (or a symlink to one) would break licence harvesting
    inside `collect_licences()`.
    """
    if path.name != "Cellar" or not path.is_dir():
        raise PackagingError(
            f"cellar override {path} must be an existing directory named 'Cellar'"
        )
    resolved = path.resolve()
    if resolved.name != "Cellar" or not resolved.is_dir():
        raise PackagingError(
            f"cellar override {path} resolves to {resolved}, which must be named 'Cellar'"
        )
    return resolved


def resolve_cellar_override(cli_value: Path | None,
                          environ: Mapping[str, str] | None = None) -> Path | None:
    """Resolve and validate `--cellar-override` or `NS_RELEASE_CELLAR_OVERRIDE`."""
    if cli_value is not None:
        return validate_cellar_override(cli_value)
    env = os.environ if environ is None else environ
    raw = env.get(CELLAR_OVERRIDE_ENV, "").strip()
    if not raw:
        return None
    return validate_cellar_override(Path(raw))


def _safe_relative_subpath(raw: str, loader: Path, ref: str) -> PurePosixPath:
    """Validate a subpath inside a keg (non-empty, relative, no '.' or '..' traversal)."""
    if not raw or raw.startswith("/"):
        raise PackagingError(f"{loader} links malformed Homebrew reference {ref}")
    parts = raw.split("/")
    if any(part in ("", ".", "..") for part in parts):
        raise PackagingError(f"{loader} links malformed Homebrew reference {ref}")
    return PurePosixPath(*parts)


def override_keg(cellar_override: Path, formula: str, loader: Path, ref: str) -> Path:
    """Return the unique `<cellar_override>/<formula>/<version>` keg, failing closed otherwise."""
    if not formula or formula in (".", "..") or "/" in formula:
        raise PackagingError(f"{loader} links invalid Homebrew formula in {ref}")
    formula_dir = cellar_override / formula
    if not formula_dir.is_dir():
        raise PackagingError(
            f"{loader} links {ref}, and cellar override {cellar_override} has no formula directory {formula}"
        )
    versions = [
        entry for entry in sorted(formula_dir.iterdir())
        if entry.is_dir() and not entry.name.startswith(".")
    ]
    if len(versions) != 1:
        names = [entry.name for entry in versions]
        raise PackagingError(
            f"{loader} links {ref}, expected exactly 1 version directory under {formula_dir}, found {names}"
        )
    keg = versions[0].resolve()
    if not keg.is_relative_to(cellar_override) or keg.parent != formula_dir.resolve():
        raise PackagingError(
            f"{loader} links {ref}, whose override keg {versions[0]} escapes {formula_dir}"
        )
    return keg


def _resolve_in_keg(keg: Path, candidates: list[PurePosixPath], loader: Path, ref: str) -> Path:
    """Resolve the first existing candidate inside `keg`, refusing symlinks escaping `keg`."""
    for rel in candidates:
        candidate = keg / rel
        if not candidate.exists():
            continue
        resolved = candidate.resolve()
        if not resolved.is_relative_to(keg):
            raise PackagingError(f"{loader} links {ref}: {candidate} resolves outside {keg} ({resolved})")
        return resolved
    tried = ", ".join(str(keg / rel) for rel in candidates)
    raise PackagingError(f"{loader} links {ref}, which was not found in overridden keg ({tried})")


def _resolve_homebrew_placeholder(ref: str, loader: Path, cellar_override: Path | None) -> Path:
    """Resolve un-poured `@@HOMEBREW_*@@` bottle references only when `loader` lives in `cellar_override`."""
    if cellar_override is None:
        raise PackagingError(
            f"{loader} links un-poured Homebrew placeholder {ref} without --cellar-override"
        )
    if not loader.resolve().is_relative_to(cellar_override):
        raise PackagingError(
            f"{loader} links Homebrew placeholder {ref} outside cellar override {cellar_override}"
        )
    if ref.startswith("@@HOMEBREW_PREFIX@@/opt/"):
        tail = ref[len("@@HOMEBREW_PREFIX@@/opt/"):]
        parts = tail.split("/", 1)
        if len(parts) != 2:
            raise PackagingError(f"{loader} links malformed Homebrew placeholder {ref}")
        formula, subpath_raw = parts
        subpath = _safe_relative_subpath(subpath_raw, loader, ref)
        keg = override_keg(cellar_override, formula, loader, ref)
        return _resolve_in_keg(keg, [subpath], loader, ref)
    if ref.startswith("@@HOMEBREW_CELLAR@@/"):
        tail = ref[len("@@HOMEBREW_CELLAR@@/"):]
        parts = tail.split("/", 2)
        if len(parts) != 3:
            raise PackagingError(f"{loader} links malformed Homebrew placeholder {ref}")
        formula, ver, subpath_raw = parts
        _safe_relative_subpath(ver, loader, ref)
        subpath = _safe_relative_subpath(subpath_raw, loader, ref)
        keg = override_keg(cellar_override, formula, loader, ref)
        return _resolve_in_keg(keg, [subpath], loader, ref)
    raise PackagingError(f"{loader} links unsupported Homebrew placeholder {ref}")


def _resolve_host_path(ref: str, loader: Path, executable: Path, rpaths: list[str]) -> Path | None:
    """Resolve `ref` via rpaths/loader/executable or direct path; return None if direct path is absent."""
    def expand(prefix_path: str) -> str:
        return (prefix_path.replace("@loader_path", str(loader.parent))
                           .replace("@executable_path", str(executable.parent)))

    if ref.startswith("@rpath/"):
        tail = ref[len("@rpath/"):]
        for rpath in rpaths:
            candidate = Path(expand(rpath)) / tail
            if candidate.exists():
                return candidate.resolve()
        raise PackagingError(f"{loader}: cannot resolve {ref} through rpaths {rpaths}")
    if ref.startswith(("@loader_path/", "@executable_path/")):
        candidate = Path(expand(ref))
        if candidate.exists():
            return candidate.resolve()
        raise PackagingError(f"{loader}: cannot resolve {ref}")
    candidate = Path(ref)
    if not candidate.exists():
        return None
    return candidate.resolve()


def resolve_reference(ref: str, loader: Path, executable: Path, rpaths: list[str],
                      cellar_override: Path | None = None) -> Path:
    """Turn a load-command reference into the file dyld would open on THIS machine (or in `cellar_override`)."""
    if cellar_override is not None:
        cellar_override = validate_cellar_override(cellar_override)
    if HOMEBREW_PLACEHOLDER_PREFIX in ref:
        return _resolve_homebrew_placeholder(ref, loader, cellar_override)

    host_path = _resolve_host_path(ref, loader, executable, rpaths)
    if host_path is not None:
        if cellar_override is not None:
            host_keg = keg_of(host_path)
            if host_keg is not None:
                formula = host_keg.parent.name
                if (cellar_override / formula).exists():
                    keg = override_keg(cellar_override, formula, loader, ref)
                    lib_rel = PurePosixPath("lib") / Path(ref).name
                    host_rel = PurePosixPath(host_path.relative_to(host_keg).as_posix())
                    candidates = [lib_rel] if host_rel == lib_rel else [lib_rel, host_rel]
                    return _resolve_in_keg(keg, candidates, loader, ref)
        return host_path

    if cellar_override is not None:
        match = POURED_HOMEBREW_PREFIX_RE.match(ref)
        if match:
            formula = match.group(1) or match.group(3)
            subpath_raw = match.group(2) or match.group(4)
            if (cellar_override / formula).exists():
                keg = override_keg(cellar_override, formula, loader, ref)
                lib_rel = PurePosixPath("lib") / Path(ref).name
                subpath = _safe_relative_subpath(subpath_raw, loader, ref)
                candidates = [lib_rel] if subpath == lib_rel else [lib_rel, subpath]
                return _resolve_in_keg(keg, candidates, loader, ref)

    raise PackagingError(f"{loader} links {ref}, which is not on this machine")


@dataclass
class Plan:
    """What to ship: each non-system dylib once, and which references in which file to rewrite."""
    executable: Path
    # bundle name -> real source file
    dylibs: dict[str, Path] = field(default_factory=dict)
    # source file (executable or real dylib path) -> [(original reference, bundle name)]
    rewrites: dict[Path, list[tuple[str, str]]] = field(default_factory=dict)
    minos: dict[Path, str] = field(default_factory=dict)


def plan_closure(executable: Path, inspector: Callable[[Path], MachO] = inspect,
                 resolver: Callable[..., Path] = resolve_reference,
                 cellar_override: Path | None = None) -> Plan:
    if cellar_override is not None:
        cellar_override = validate_cellar_override(cellar_override)
    executable = executable.resolve()
    plan = Plan(executable=executable)
    queue = [executable]
    seen: set[Path] = set()
    while queue:
        current = queue.pop(0)
        if current in seen:
            continue
        seen.add(current)
        info = inspector(current)
        if info.minos:
            plan.minos[current] = info.minos
        edits = []
        for ref in info.deps:
            if is_system(ref):
                continue
            if cellar_override is None:
                source = resolver(ref, current, executable, info.rpaths)
            else:
                source = resolver(ref, current, executable, info.rpaths, cellar_override=cellar_override)
            # Name the bundled copy after the reference (e.g. libSDL3.0.dylib), which is what
            # the library's own compatibility contract uses, not after a versioned real file.
            name = Path(ref).name
            known = plan.dylibs.get(name)
            if known is not None and known != source:
                raise PackagingError(
                    f"two different libraries would both ship as Frameworks/{name}: "
                    f"{known} and {source}")
            plan.dylibs[name] = source
            edits.append((ref, name))
            queue.append(source)
        plan.rewrites[current] = edits
    return plan


def helper_info_plist(version: str | None = None, minos: str = RELEASE_MACOS_TARGET) -> bytes:
    """Build the Option B Info.plist for `Contents/Helpers/SheepStation Machine.app`."""
    ver = version or app_version()
    payload = {
        "CFBundleDevelopmentRegion": "English",
        "CFBundleDisplayName": HELPER_DISPLAY_NAME,
        "CFBundleExecutable": BINARY_NAME,
        "CFBundleIconFile": "icon.icns",
        "CFBundleIdentifier": HELPER_BUNDLE_ID,
        "CFBundleInfoDictionaryVersion": "6.0",
        "CFBundleName": HELPER_DISPLAY_NAME,
        "CFBundlePackageType": "APPL",
        "CFBundleShortVersionString": ver,
        "CFBundleVersion": ver,
        "LSMinimumSystemVersion": minos,
        "LSUIElement": False,
        "NSHighResolutionCapable": True,
        "NSMicrophoneUsageDescription": MICROPHONE_USAGE_DESCRIPTION,
        "NSCameraUsageDescription": CAMERA_USAGE_DESCRIPTION,
    }
    return plistlib.dumps(payload, fmt=plistlib.FMT_XML)


def discover_host_service_helpers(
    emulator: Path,
    specs: tuple[HostServiceHelperSpec, ...] = HOST_SERVICE_HELPERS,
) -> tuple[dict[str, Path], dict[str, Path]]:
    """Locate optional sibling host-service helper binaries and data files beside `emulator`.

    Returns `(helper_executables, helper_files)` keyed by bundle-relative path under `Contents/`.
    Executable binaries map to `Contents/MacOS/`; required sibling data files map to
    `Contents/Resources/` (`HELPER_RESOURCES_REL`) so Apple `codesign` never rejects non-Mach-O
    data files inside `Contents/MacOS/`.
    """
    parent = emulator.parent
    executables: dict[str, Path] = {}
    files: dict[str, Path] = {}

    for spec in specs:
        helper = parent / spec.binary_name
        if not (helper.is_file() and os.access(helper, os.X_OK)):
            continue
        for sibling_name in spec.required_sibling_files:
            sibling = parent / sibling_name
            if not sibling.is_file():
                raise PackagingError(
                    f"found {helper} without required sibling file {sibling}"
                )
            files[f"{HELPER_RESOURCES_REL}/{sibling_name}"] = sibling
        executables[spec.bundle_rel] = helper

    return executables, files


def stage(plan: Plan, stage_dir: Path,
          extra_executables: dict[str, Plan] | None = None,
          helper_extra_executables: dict[str, Plan] | None = None,
          helper_extra_files: dict[str, Path] | None = None,
          helper_icon: Path = HELPER_ICON_SOURCE,
          helper_version: str | None = None) -> dict[str, Path]:
    """Copy and rewrite the helper `.app` and outer extra-executable closures into `stage_dir`."""
    if stage_dir.exists():
        shutil.rmtree(stage_dir)
    (stage_dir / HELPER_CONTENTS_REL / "MacOS").mkdir(parents=True)
    (stage_dir / HELPER_FRAMEWORKS_REL).mkdir(parents=True)
    (stage_dir / HELPER_RESOURCES_REL).mkdir(parents=True)
    (stage_dir / "MacOS").mkdir(parents=True)
    (stage_dir / "Frameworks").mkdir()
    staged: dict[str, Path] = {}
    helper_origin: dict[Path, Path] = {}
    helper_dylibs: dict[str, Path] = dict(plan.dylibs)
    helper_rewrites: dict[Path, list[tuple[str, str]]] = dict(plan.rewrites)
    non_macho_rels: set[str] = {f"{HELPER_RESOURCES_REL}/icon.icns", HELPER_PLIST_REL}

    binary = stage_dir / HELPER_BINARY_REL
    shutil.copy2(plan.executable, binary)
    staged[HELPER_BINARY_REL] = binary
    helper_origin[plan.executable] = binary
    for rel, helper_plan in sorted((helper_extra_executables or {}).items()):
        for name, source in helper_plan.dylibs.items():
            known = helper_dylibs.get(name)
            if known is not None and known != source:
                raise PackagingError(
                    f"two different libraries would both ship as {HELPER_FRAMEWORKS_REL}/{name}: "
                    f"{known} and {source}")
            helper_dylibs[name] = source
        for src, edits in helper_plan.rewrites.items():
            helper_rewrites.setdefault(src, edits)
        target = stage_dir / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(helper_plan.executable, target)
        staged[rel] = target
        helper_origin[helper_plan.executable] = target
    for name, source in sorted(helper_dylibs.items()):
        target = stage_dir / HELPER_FRAMEWORKS_REL / name
        shutil.copy2(source, target)
        staged[f"{HELPER_FRAMEWORKS_REL}/{name}"] = target
        helper_origin[source] = target
    for rel, src in sorted((helper_extra_files or {}).items()):
        if "MacOS" in PurePosixPath(rel).parts:
            raise PackagingError(
                f"non-Mach-O helper data file {rel} must not be staged inside Contents/MacOS/ "
                "(Apple codesign rejects data files there; stage under Contents/Resources/)"
            )
        target = stage_dir / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, target)
        target.chmod(0o644)
        staged[rel] = target
        non_macho_rels.add(rel)

    if not helper_icon.is_file():
        raise PackagingError(f"helper app icon is missing: {helper_icon}")
    icon_target = stage_dir / HELPER_RESOURCES_REL / "icon.icns"
    shutil.copy2(helper_icon, icon_target)
    icon_target.chmod(0o644)
    staged[f"{HELPER_RESOURCES_REL}/icon.icns"] = icon_target

    plist_target = stage_dir / HELPER_PLIST_REL
    plist_target.write_bytes(helper_info_plist(version=helper_version))
    plist_target.chmod(0o644)
    staged[HELPER_PLIST_REL] = plist_target

    outer_dylibs: dict[str, Path] = {}
    outer_rewrites: dict[Path, list[tuple[str, str]]] = {}
    outer_origin: dict[Path, Path] = {}
    extra = extra_executables or {}
    for _rel, extra_plan in sorted(extra.items()):
        for name, source in extra_plan.dylibs.items():
            known = outer_dylibs.get(name)
            if known is not None and known != source:
                raise PackagingError(
                    f"two different libraries would both ship as Frameworks/{name}: "
                    f"{known} and {source}")
            outer_dylibs[name] = source
        for src, edits in extra_plan.rewrites.items():
            outer_rewrites.setdefault(src, edits)

    for rel, extra_plan in sorted(extra.items()):
        target = stage_dir / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(extra_plan.executable, target)
        staged[rel] = target
        outer_origin[extra_plan.executable] = target
    for name, source in sorted(outer_dylibs.items()):
        target = stage_dir / "Frameworks" / name
        shutil.copy2(source, target)
        staged[f"Frameworks/{name}"] = target
        outer_origin[source] = target

    machos: list[Path] = []
    for rel, path in staged.items():
        if rel in non_macho_rels:
            continue
        path.chmod(0o755)
        machos.append(path)

    for origin_map, rewrites in ((helper_origin, helper_rewrites), (outer_origin, outer_rewrites)):
        for source, edits in rewrites.items():
            target = origin_map[source]
            argv = ["install_name_tool"]
            if target.parent.name == "Frameworks":
                argv += ["-id", FRAMEWORK_REF + target.name]
            for ref, name in edits:
                argv += ["-change", ref, FRAMEWORK_REF + name]
            if len(argv) > 1:
                run(argv + [str(target)])

    # Sign leaves first. The rewrite invalidated every signature, and arm64 macOS kills a
    # process that maps an unsigned or mis-signed page.
    for path in sorted(machos, key=lambda p: p.parent.name != "Frameworks"):
        run(["codesign", "--force", "--sign", "-", "--timestamp=none", str(path)])
    return staged


# --- Licence notices (#2529) -----------------------------------------------------------------
#
# Every dylib this script copies is someone else's work under its own licence (Zlib for SDL3,
# GPL-2.0-or-later AND LGPL-2.1-or-later for vde, LGPL-2.1-or-later for unar). Shipping the binary
# without the licence text breaks the condition almost all of them share. The list is NOT
# hard-coded: it is whatever `plan_closure` found, so a new link dependency arrives with a licence
# or stops the build. Additionally, #3740 enforces that every bundled Homebrew package's SPDX
# expression is GPL-2.0-or-later compatible and that zero libvncserver/libssl/libcrypto ship.
#
# Source of the texts: the Homebrew keg each dylib was copied from, which ships the upstream
# LICENSE/COPYING files at its root (and, for libjpeg-turbo, under share/doc). A dylib with no
# keg, or a keg with no licence file, is a PackagingError -- never a silent omission. What this
# does NOT establish: that the texts found are complete for every file in the library (we copy
# what upstream ships). The Rust/JS dependencies compiled into the SheepStation executable itself
# are a separate step (#2549, `install_app_dependency_notices`).

LICENCE_DIR = "Resources/Licenses"
LICENCE_INDEX = "README.txt"
# The public source repository named by the GPL source offer in the shipped Licenses README.
# WHY (technical): this is the Python twin of `PROJECT_REPO_URL` in
# `SheepStation/src/shared/project-links.ts` and `src-tauri/src/main.rs` (#3651); a test keeps the
# three identical. WHY (plain): a source offer must name a repository every recipient can open;
# the private development repository (`khawkins98/NewSheep`) is not one. Limit: the public
# repository is created at the cutover (#3646); until then this URL 404s.
REPO_URL = "https://github.com/khawkins98/SheepStation"
# Release packaging refuses to ship a GPL source offer nobody can follow (#3646 red-team).
# WHY (technical): REPO_URL 404s until the cutover, so a pre-cutover release would carry a dead
# offer. Before staging, `check_source_offer` asks the GitHub API, ANONYMOUSLY (a recipient has no
# token), whether the repository and the release tag exist; anything but HTTP 200 refuses.
# WHY (plain): the offer is a licence obligation, and an offer that 404s does not meet it.
# Override for pre-cutover private builds: --source-offer-url / NS_SOURCE_OFFER_URL names where
# the source actually is (e.g. the private archive for invited testers). A GitHub override is
# checked with the packager's own `gh` credentials (a private repository is never anonymously
# reachable); any other https URL is recorded as unverified. The README then says the URL was
# provided at packaging time, never "the public repository", and says when the tag is unverified.
# The release tag is the version being packaged (--release-tag / NS_RELEASE_TAG, the same string
# that names the release zip, e.g. v0.1.0-alpha.4); it is required, and must be `v<app version>`
# optionally followed by `-<prerelease>`, so a bare v0.1.0 default can never name a missing tag.
# Limits: a 200 proves the tag exists at packaging time, not that it matches this build's source,
# nor that it stays published. Development builds (`pnpm build`) never run this script.
SOURCE_OFFER_ENV = "NS_SOURCE_OFFER_URL"
RELEASE_TAG_ENV = "NS_RELEASE_TAG"
OFFER_PUBLIC = "public"
OFFER_OVERRIDE_VERIFIED = "override-verified"
OFFER_OVERRIDE_UNVERIFIED = "override-unverified"
GITHUB_REPO_URL = re.compile(r"https://github\.com/([A-Za-z0-9][A-Za-z0-9-]{0,38})/([A-Za-z0-9._-]{1,100})\Z")
RELEASE_TAG = re.compile(r"[A-Za-z0-9][A-Za-z0-9._+-]{0,100}\Z")
# Upstream licence file names (LICENSE, LICENSE.txt, COPYING.libvdeplug, COPYRIGHT, NOTICE...).
LICENCE_NAME = re.compile(r"^(licen[cs]e|copying|copyright|notice)([._-].*)?$", re.IGNORECASE)
# A markdown link to a sibling file, e.g. libjpeg-turbo's LICENSE.md -> [README.ijg](README.ijg),
# which is where the IJG licence text actually lives.
SIBLING_LINK = re.compile(r"\]\(([A-Za-z0-9._-]+)\)")


@dataclass
class LicencedPackage:
    """One upstream package (a Homebrew keg) that supplied one or more bundled dylibs."""
    name: str
    version: str
    keg: Path
    dylibs: list[str] = field(default_factory=list)
    files: list[Path] = field(default_factory=list)
    spdx: str | None = None
    source_url: str | None = None


def keg_of(path: Path) -> Path | None:
    """The Homebrew keg (`.../Cellar/<formula>/<version>`) a real file lives in, if any."""
    for ancestor in path.parents:
        if ancestor.parent.parent.name == "Cellar":
            return ancestor
    return None


def licence_files(keg: Path) -> list[Path]:
    """Upstream licence texts in a keg: its root, then share/doc/*/, plus linked siblings."""
    found: list[Path] = []
    places = [keg] + sorted(p for p in (keg / "share" / "doc").glob("*") if p.is_dir())
    for place in places:
        for candidate in sorted(place.iterdir()):
            if candidate.is_file() and LICENCE_NAME.match(candidate.name):
                found.append(candidate)
    for licence in list(found):
        try:
            text = licence.read_text(errors="replace")
        except OSError:
            continue
        for target in SIBLING_LINK.findall(text):
            sibling = licence.parent / target
            if sibling.is_file() and sibling not in found:
                found.append(sibling)
    # The same text at the keg root and under share/doc ships once.
    unique: dict[str, Path] = {}
    for path in found:
        unique.setdefault(path.name, path)
    return list(unique.values())


def read_sbom(keg: Path, name: str) -> tuple[str | None, str | None]:
    """(SPDX licence id, upstream source URL) from the keg's Homebrew SBOM, when it has them."""
    try:
        data = json.loads((keg / "sbom.spdx.json").read_text())
    except (OSError, ValueError):
        return None, None
    for package in data.get("packages", []):
        if package.get("name") == name:
            spdx = package.get("licenseConcluded") or package.get("licenseDeclared")
            url = package.get("downloadLocation")
            return (None if spdx in (None, "NOASSERTION") else spdx,
                    None if url in (None, "NOASSERTION") else url)
    return None, None


def collect_licences(dylibs: dict[str, Path],
                     executables: dict[str, Path] | None = None) -> list[LicencedPackage]:
    """Group bundled dylibs/tools by keg and find each keg's licence text; refuse any without one."""
    packages: dict[Path, LicencedPackage] = {}
    missing = []
    artifacts: list[tuple[str, str, Path]] = [
        (f"Frameworks/{bundle_name}", bundle_name, source)
        for bundle_name, source in sorted(dylibs.items())
    ]
    for bundle_rel, source in sorted((executables or {}).items()):
        artifacts.append((bundle_rel, bundle_rel, source))
    for location, provided, source in artifacts:
        keg = keg_of(source.resolve())
        if keg is None:
            missing.append(f"{location} ({source}) is not from a Homebrew keg, "
                           "so there is no upstream licence file to copy")
            continue
        package = packages.get(keg)
        if package is None:
            spdx, url = read_sbom(keg, keg.parent.name)
            package = packages[keg] = LicencedPackage(
                name=keg.parent.name, version=keg.name, keg=keg,
                files=licence_files(keg), spdx=spdx, source_url=url)
        package.dylibs.append(provided)
    for package in packages.values():
        if not package.files:
            missing.append(f"{package.name} {package.version} ({package.keg}) ships no "
                           f"LICENSE/COPYING file; it supplies {', '.join(package.dylibs)}")
    if missing:
        raise PackagingError("refusing to bundle a library or tool without its licence text:\n  "
                             + "\n  ".join(missing))
    return sorted(packages.values(), key=lambda p: p.name)


def app_version() -> str:
    """The app version from tauri.conf.json, the default release tag's source."""
    return json.loads((APP_ROOT / "src-tauri" / "tauri.conf.json").read_text())["version"]


def resolve_source_offer(override: str | None,
                         environ: Mapping[str, str] = os.environ) -> tuple[str, bool]:
    """(source-offer URL, explicitly overridden?). Refuses anything but a GitHub repository URL."""
    explicit = (override or environ.get(SOURCE_OFFER_ENV, "")).strip()
    url = explicit or REPO_URL
    if not re.fullmatch(r"https://[^\s]+", url):
        raise PackagingError(f"source offer URL {url!r} is not an https URL "
                             f"(--source-offer-url / {SOURCE_OFFER_ENV})")
    return url, bool(explicit)


def resolve_release_tag(tag: str | None, version: str,
                        environ: Mapping[str, str] = os.environ) -> str:
    """The tag being released: v<version> or v<version>-<prerelease>; required, never defaulted."""
    tag = (tag or environ.get(RELEASE_TAG_ENV, "")).strip()
    if not tag:
        raise PackagingError(
            f"name the release being packaged with --release-tag (or {RELEASE_TAG_ENV}), e.g. "
            f"v{version}-alpha.N: the same string that names the release zip. The GPL source offer "
            "points at this tag, so it must exist.")
    if not re.fullmatch(rf"v{re.escape(version)}(?:-[0-9A-Za-z][0-9A-Za-z.]*)?", tag):
        raise PackagingError(f"release tag {tag!r} does not match this app's version {version} "
                             f"(expected v{version} or v{version}-<prerelease>, e.g. v{version}-alpha.N)")
    return tag


def gh_status(api_url: str) -> int | str:
    """Like http_status, but through the packager's authenticated, read-only `gh api` GET."""
    path = api_url.removeprefix("https://api.github.com/")
    try:
        proc = subprocess.run(["gh", "api", "--hostname", "github.com", "-X", "GET", path],
                              capture_output=True, text=True, timeout=15)
    except FileNotFoundError:
        return "gh is not installed"
    except subprocess.TimeoutExpired:
        return "gh api timed out after 15 s"
    if proc.returncode == 0:
        return 200
    return "gh api: " + ((proc.stderr or "").strip().splitlines() or [f"exit {proc.returncode}"])[-1]


def http_status(url: str) -> int | str:
    """Anonymous HEAD request: the HTTP status, or a short reason when there is no response."""
    import urllib.error
    import urllib.request
    request = urllib.request.Request(url, method="HEAD", headers={
        "User-Agent": "sheepstation-package-release", "Accept": "application/vnd.github+json"})
    try:
        with urllib.request.urlopen(request, timeout=15) as response:
            return response.status
    except urllib.error.HTTPError as error:
        error.close()
        return error.code
    except (urllib.error.URLError, OSError) as error:
        return f"unreachable: {getattr(error, 'reason', error)}"


def check_source_offer(url: str, tag: str,
                       status: Callable[[str], int | str] | None = None,
                       public: bool = True) -> None:
    """Refuse unless `url` and its release `tag` resolve (see SOURCE_OFFER_ENV).

    public=True asks anonymously (the default offer); False uses the packager's gh (an override).
    """
    import urllib.parse
    status = status or (http_status if public else gh_status)
    reach = "publicly reachable" if public else "reachable with your gh credentials"
    match = GITHUB_REPO_URL.match(url)
    if not match:
        raise PackagingError(f"source offer URL {url!r} is not https://github.com/OWNER/REPO")
    if not RELEASE_TAG.match(tag):
        raise PackagingError(f"release tag {tag!r} is not a plain tag name (--release-tag)")
    owner, name = match.groups()
    api = f"https://api.github.com/repos/{owner}/{name}"
    for what, endpoint in (("repository", api),
                           (f"release tag {tag}", f"{api}/git/ref/tags/{urllib.parse.quote(tag)}")):
        result = status(endpoint)
        if result != 200:
            raise PackagingError(
                f"GPL source offer: {what} of {url} is not {reach} "
                f"({'HTTP ' + str(result) if isinstance(result, int) else result}). The shipped "
                "Licenses README would name a source a recipient cannot open. Publish the "
                f"repository and push tag {tag} (or pass --release-tag), or, for a pre-cutover "
                f"private build, pass --source-offer-url / set {SOURCE_OFFER_ENV} to the repository "
                "actually used.")


def source_offer_text(source_url: str, release_tag: str | None, kind: str) -> list[str]:
    """The README's source-offer sentence; an override is never called the public repository."""
    if kind == OFFER_PUBLIC:
        tag = f"(release tag {release_tag})." if release_tag else "(the release tag matching this app)."
        return ["The corresponding source for SheepShaver/NewSheep and SheepStation is the public",
                f"repository {source_url} {tag}"]
    verified = "" if kind == OFFER_OVERRIDE_VERIFIED else ", not verified at packaging time"
    return ["The corresponding source for SheepShaver/NewSheep and SheepStation is available at",
            f"{source_url} (provided at packaging time via --source-offer-url), release tag "
            f"{release_tag}{verified}."]


def licence_index(packages: list[LicencedPackage], own_dir: str,
                  source_url: str = REPO_URL, release_tag: str | None = None,
                  offer: str = OFFER_PUBLIC) -> str:
    """The plain-text guide at Contents/Resources/Licenses/README.txt."""
    lines = [
        "SheepStation third-party notices",
        "================================",
        "",
        f"SheepStation bundles the NewSheep build of SheepShaver (Contents/{HELPER_BINARY_REL})",
        "and the libraries/tools below (helper/outer Frameworks, Contents/MacOS). Each directory here",
        "holds the licence text(s) shipped by that package's upstream release, copied from the",
        "Homebrew build that was bundled.",
        "",
        f"{own_dir}/",
        "  SheepStation and SheepShaver / NewSheep: GNU GPL version 2 or (at your option) any",
        "  later version (COPYING). CREDITS.md lists the people behind it.",
        "  The compiled Contents/MacOS/SheepStation launcher uses the later-version",
        "  option under GNU GPL version 3 (COPYING.GPLv3) for its Apache-2.0 dependencies.",
        "  slirp/COPYRIGHT covers the slirp networking code inside SheepShaver.",
        f"  Source: {source_url}",
        "",
    ]
    for package in packages:
        lines.append(f"{package.name}-{package.version}/")
        lines.append(f"  Provides: {', '.join(package.dylibs)}")
        if package.spdx:
            lines.append(f"  Licence (Homebrew SBOM): {package.spdx}")
        lines.append(f"  Files: {', '.join(p.name for p in package.files)}")
        if package.source_url:
            lines.append(f"  Upstream source: {package.source_url}")
        lines.append("")
    copyleft = [p.name for p in packages if p.spdx and "GPL" in p.spdx]
    lines += [
        "Source code",
        "-----------",
        "SheepStation and SheepShaver are licensed under the GNU GPL, version 2 or later.",
        *([f"Per the Homebrew SBOM, these bundled packages carry a GPL or LGPL licence: "
           f"{', '.join(copyleft)}."] if copyleft else []),
        "Each directory's own licence text governs; this summary is only a guide.",
        *source_offer_text(source_url, release_tag, offer),
        "The bundled libraries and tools are unmodified Homebrew builds of the upstream releases listed",
        "above; their source is at the upstream URLs given, and the build recipes are the",
        "Homebrew formulae of the same name (https://github.com/Homebrew/homebrew-core).",
        "",
    ]
    return "\n".join(lines)


# --- #3740 GPLv2 Licence Guard ------------------------------------------------------------------
#
# Engine-side VNC has been removed (#3813, #3815) so the shipped `SheepShaver` engine and
# its dynamic library closure contain zero `libvncserver` and zero OpenSSL (`Apache-2.0`).
# `is_gplv2_compatible_spdx` fails closed on anything outside the vetted allowlist below
# (including `Apache-2.0`, `OpenSSL`, `SSLEAY`, `GPL-3.0*`, `LGPL-3.0*`, `AGPL-*`, `NOASSERTION`,
# empty/None, or malformed/unknown tokens).

FORBIDDEN_GPLV2_DYLIB_RE = re.compile(r"(libvncserver|libssl|libcrypto)", re.IGNORECASE)
FORBIDDEN_GPLV2_PACKAGE_RE = re.compile(r"(libvncserver|openssl|libssl|libcrypto)", re.IGNORECASE)
SPDX_LINE_RE = re.compile(r"^\s*(?:Licence \(Homebrew SBOM\)|SPDX)\s*:\s*(.*)$")

GPLV2_COMPATIBLE_SPDX_ALLOWLIST: frozenset[str] = frozenset({
    "0BSD",
    "BSD-2-Clause",
    "BSD-3-Clause",
    "BSD-3-Clause-Clear",
    "BSL-1.0",
    "CC0-1.0",
    "GPL-2.0",
    "GPL-2.0+",
    "GPL-2.0-only",
    "GPL-2.0-or-later",
    "IJG",
    "ISC",
    "LGPL-2.0",
    "LGPL-2.0+",
    "LGPL-2.0-only",
    "LGPL-2.0-or-later",
    "LGPL-2.1",
    "LGPL-2.1+",
    "LGPL-2.1-only",
    "LGPL-2.1-or-later",
    "Libpng",
    "MIT",
    "MIT-0",
    "NCSA",
    "PostgreSQL",
    "Unlicense",
    "WTFPL",
    "X11",
    "Zlib",
    "bzip2-1.0.6",
    "curl",
    "libpng-2.0",
})


def is_gplv2_compatible_spdx(expr: str | None) -> bool:
    """Return True iff `expr` is a valid SPDX expression compatible with GPL-2.0-or-later.

    Parses parenthesized boolean expressions (`AND` requires all operands compatible; `OR` requires
    at least one operand compatible). Fails closed on empty/`None`/`NOASSERTION`, syntax errors,
    `WITH` exceptions, `Apache-2.0`, `OpenSSL`, `SSLEAY`, `GPL-3.0*`, `LGPL-3.0*`, `AGPL-*`, or
    any unknown token (#3740).
    """
    if not isinstance(expr, str) or not expr.strip():
        return False
    tokens = re.findall(r"\(|\)|[^\s()]+", expr)
    if not tokens:
        return False
    pos = 0

    class _ParseError(Exception):
        pass

    def peek() -> str | None:
        return tokens[pos] if pos < len(tokens) else None

    def consume() -> str:
        nonlocal pos
        tok = tokens[pos]
        pos += 1
        return tok

    def parse_or() -> bool:
        value = parse_and()
        while peek() == "OR":
            consume()
            rhs = parse_and()
            value = value or rhs
        return value

    def parse_and() -> bool:
        value = parse_atom()
        while peek() == "AND":
            consume()
            rhs = parse_atom()
            value = value and rhs
        return value

    def parse_atom() -> bool:
        tok = peek()
        if tok is None or tok in (")", "AND", "OR", "WITH"):
            raise _ParseError()
        if tok == "(":
            consume()
            inner = parse_or()
            if peek() != ")":
                raise _ParseError()
            consume()
            return inner
        license_id = consume()
        # Fail closed on `WITH <exception>` unless explicitly vetted.
        if peek() == "WITH":
            raise _ParseError()
        return license_id in GPLV2_COMPATIBLE_SPDX_ALLOWLIST

    try:
        result = parse_or()
        if pos != len(tokens):
            return False
        return result
    except _ParseError:
        return False


def stage_licences(dylibs: dict[str, Path], stage_dir: Path,
                   repo_root: Path = REPO_ROOT,
                   executables: dict[str, Path] | None = None,
                   source_url: str = REPO_URL,
                   release_tag: str | None = None,
                   offer: str = OFFER_PUBLIC) -> dict[str, Path]:
    """Stage licence texts for every bundled dylib/tool plus NewSheep's own; return bundle path map.

    Kept separate from `stage()` (and called after it, since `stage()` empties `stage_dir`) so
    packaging steps that add other payloads do not have to touch this one.
    """
    packages = collect_licences(dylibs, executables=executables)
    for bundle_name in sorted(dylibs):
        if FORBIDDEN_GPLV2_DYLIB_RE.search(bundle_name):
            raise PackagingError(
                f"refusing to bundle Frameworks/{bundle_name}: forbidden under #3740 GPLv2 release policy"
            )
    for bundle_rel in sorted(executables or {}):
        if FORBIDDEN_GPLV2_DYLIB_RE.search(Path(bundle_rel).name):
            raise PackagingError(
                f"refusing to bundle {bundle_rel}: forbidden under #3740 GPLv2 release policy"
            )
    for package in packages:
        if FORBIDDEN_GPLV2_PACKAGE_RE.search(package.name):
            raise PackagingError(
                f"refusing to bundle {package.name} {package.version} ({', '.join(package.dylibs)}): "
                "forbidden under #3740 GPLv2 release policy"
            )
        if not is_gplv2_compatible_spdx(package.spdx):
            raise PackagingError(
                f"refusing to bundle {package.name} {package.version} ({', '.join(package.dylibs)}): "
                f"Homebrew SBOM SPDX licence {package.spdx!r} is not GPLv2-compatible (#3740)"
            )
    root = stage_dir / "Licenses"
    if root.exists():
        shutil.rmtree(root)
    staged: dict[str, Path] = {}

    def put(relative: str, source: Path | None = None, text: str | None = None) -> None:
        target = root / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        if source is not None:
            shutil.copyfile(source, target)
        else:
            target.write_text(text or "")
        target.chmod(0o644)
        staged[f"{LICENCE_DIR}/{relative}"] = target

    own_dir = "NewSheep"
    own = {name: repo_root / name for name in ("COPYING", "COPYING.GPLv3", "COPYRIGHT", "CREDITS.md")}
    # slirp is compiled into the engine, and its licence asks binary copies to carry this notice.
    own["slirp/COPYRIGHT"] = repo_root / "SheepShaver/src/slirp/COPYRIGHT"
    absent = [str(p) for p in own.values() if not is_licence_text(p)]
    if absent:
        raise PackagingError(f"NewSheep's own notice is missing or empty: {', '.join(absent)}")
    for name, path in own.items():
        put(f"{own_dir}/{name}", source=path)
    for package in packages:
        for path in package.files:
            put(f"{package.name}-{package.version}/{path.name}", source=path)
    put(LICENCE_INDEX, text=licence_index(packages, own_dir, source_url, release_tag, offer))
    return staged


def licence_problems(app: Path) -> list[str]:
    """Check the shipped licence texts and the index of bundled dylibs."""
    licences = app / "Contents" / LICENCE_DIR
    index = licences / LICENCE_INDEX
    if not index.is_file():
        return [f"no licence index at {index.relative_to(app)}"]
    text = index.read_text(errors="replace")
    problems = []
    for fw_rel in ("Frameworks", HELPER_FRAMEWORKS_REL):
        frameworks = app / "Contents" / fw_rel
        dylibs = sorted(frameworks.glob("*.dylib")) if frameworks.is_dir() else []
        for d in dylibs:
            if d.name not in text:
                problems.append(f"{fw_rel}/{d.name} has no entry in {index.relative_to(app)}")
    for name in ("COPYING", "COPYING.GPLv3"):
        notice = licences / "NewSheep" / name
        if not is_licence_text(notice):
            problems.append(f"missing or empty licence at {notice.relative_to(app)}")
    return problems


def _parse_readme_sections(text: str) -> list[tuple[str, list[str]]]:
    lines = text.splitlines()
    sections: list[tuple[str, list[str]]] = []
    i = 0
    while i < len(lines):
        line = lines[i]
        if line and not line[0].isspace() and line.endswith("/"):
            name = line[:-1]
            body: list[str] = []
            i += 1
            while i < len(lines) and (lines[i].startswith(" ") or lines[i].startswith("\t")):
                body.append(lines[i])
                i += 1
            sections.append((name, body))
            continue
        i += 1
    return sections


def _audit_readme_homebrew_spdx(app: Path, index: Path,
                                sources: list[SheepSSLSource] | None = None) -> list[str]:
    """Audit non-SheepSSL Homebrew package sections and SPDX lines in `Licenses/README.txt`."""
    if not index.is_file():
        return [f"no licence index at {index.relative_to(app)} for #3740 GPLv2 audit"]
    text = index.read_text(errors="replace")
    problems: list[str] = []
    try:
        ssl_sources = sources if sources is not None else sheepssl_sources()
        sheepssl_dirs = {s.notice_dir for s in ssl_sources}
    except PackagingError as exc:
        sheepssl_dirs = set()
        problems.append(str(exc))

    lines = text.splitlines()
    sections = _parse_readme_sections(text)

    for lineno, raw_line in enumerate(lines, 1):
        match = SPDX_LINE_RE.match(raw_line)
        if match:
            spdx_val = match.group(1).strip()
            if not is_gplv2_compatible_spdx(spdx_val):
                problems.append(
                    f"{index.relative_to(app)}:{lineno}: GPLv2-incompatible or unknown SPDX "
                    f"licence {spdx_val!r} (#3740)"
                )

    covered_provides: set[str] = set()
    for name, body in sections:
        provides: list[str] = []
        spdx_values: list[str] = []
        has_licence_taken = False
        for raw in body:
            stripped = raw.strip()
            if stripped.startswith("Provides:"):
                provides.extend(item.strip() for item in stripped.split(":", 1)[1].split(",") if item.strip())
            if stripped.startswith("Licence taken:"):
                has_licence_taken = True
            match = SPDX_LINE_RE.match(raw)
            if match:
                spdx_values.append(match.group(1).strip())

        if FORBIDDEN_GPLV2_PACKAGE_RE.search(name) or any(
            FORBIDDEN_GPLV2_DYLIB_RE.search(item) for item in provides
        ):
            problems.append(
                f"{index.relative_to(app)}: forbidden package or library in {name}/ (#3740)"
            )
            continue

        is_static_sheepssl = (
            name in sheepssl_dirs
            and not spdx_values
            and has_licence_taken
            and provides == [f"MacOS/{BINARY_NAME} (static)"]
        )
        if name == "upgrade-disc":
            if spdx_values or provides != [f"Contents/{UPGRADE_DISC_DIR}"]:
                problems.append(
                    f"{index.relative_to(app)}: upgrade-disc/ must declare exact "
                    f"Provides: Contents/{UPGRADE_DISC_DIR} with no SPDX line (#3740)"
                )
            continue

        is_non_homebrew = not spdx_values and (
            name == "NewSheep"
            or name == SHEEPSSL_NOTICE_DIR
            or (name == "guest-tools" and any(p.startswith(f"Contents/{GUEST_TOOLS_DIR}") for p in provides))
            or is_static_sheepssl
        )
        if is_non_homebrew:
            continue

        if not spdx_values:
            problems.append(
                f"{index.relative_to(app)}: Homebrew package {name}/ is missing a recorded SPDX "
                "licence line (#3740)"
            )
            continue
        if all(is_gplv2_compatible_spdx(val) for val in spdx_values):
            covered_provides.update(provides)

    contents = app / "Contents"
    for fw_rel in ("Frameworks", HELPER_FRAMEWORKS_REL):
        fw_dir = contents / fw_rel
        if fw_dir.is_dir():
            for dylib in sorted(fw_dir.glob("*.dylib")):
                if dylib.name not in covered_provides:
                    problems.append(
                        f"{fw_rel}/{dylib.name} lacks a GPLv2-verified Homebrew SPDX entry in "
                        f"{index.relative_to(app)} (#3740)"
                    )
    unar_bin = contents / "MacOS" / UNAR_NAME
    if unar_bin.exists() and f"MacOS/{UNAR_NAME}" not in covered_provides:
        problems.append(
            f"MacOS/{UNAR_NAME} lacks a GPLv2-verified Homebrew SPDX entry in "
            f"{index.relative_to(app)} (#3740)"
        )
    return problems


def gplv2_licence_problems(app: Path, inspector: Callable[[Path], MachO] = inspect,
                           sources: list[SheepSSLSource] | None = None) -> list[str]:
    """Fail closed if the app carries VNC/OpenSSL Mach-Os/deps or GPLv2-incompatible SPDX (#3740)."""
    problems: list[str] = []
    contents = app / "Contents"
    for fw_rel in ("Frameworks", HELPER_FRAMEWORKS_REL):
        fw_dir = contents / fw_rel
        if fw_dir.is_dir():
            for entry in sorted(fw_dir.glob("*.dylib")):
                if FORBIDDEN_GPLV2_DYLIB_RE.search(entry.name):
                    problems.append(
                        f"{entry.relative_to(app)} is a forbidden bundled library (#3740)"
                    )

    for path in sorted(app.rglob("*")):
        if path.is_symlink() and path.suffix == ".dylib" and FORBIDDEN_GPLV2_DYLIB_RE.search(path.name):
            problems.append(f"{path.relative_to(app)} is a forbidden bundled library symlink (#3740)")
            continue
        if not is_macho(path):
            continue
        rel = path.relative_to(app)
        if FORBIDDEN_GPLV2_DYLIB_RE.search(path.name):
            problems.append(f"{rel} is a forbidden GPLv2-incompatible/VNC Mach-O (#3740)")
        try:
            info = inspector(path)
        except (OSError, ValueError, PackagingError) as exc:
            problems.append(f"cannot inspect dependencies of {rel} for #3740 GPLv2 audit: {exc}")
            continue
        refs = list(info.deps) + ([info.own_id] if info.own_id else [])
        for ref in refs:
            if FORBIDDEN_GPLV2_DYLIB_RE.search(Path(ref).name) or FORBIDDEN_GPLV2_DYLIB_RE.search(ref):
                problems.append(
                    f"{rel} references {ref} (forbidden under #3740 GPLv2 release policy)"
                )

    problems += _audit_readme_homebrew_spdx(app, contents / LICENCE_DIR / LICENCE_INDEX, sources=sources)
    return problems


def overlay(staged: dict[str, Path], minos: str | None) -> dict:
    mac: dict = {"files": {dest: str(path) for dest, path in sorted(staged.items())}}
    if minos:
        mac["minimumSystemVersion"] = minos
    return {"bundle": {"macOS": mac}}


def deployment_problems(app: Path, inspector: Callable[[Path], MachO] = inspect) -> list[str]:
    """Check the real Mach-O load commands across the entire bundle.

    A plist alone cannot lower a binary's OS requirement. Refuse a newer or
    unknown Mach-O target rather than label an incompatible bundle as 26.2.
    """
    problems = []
    try:
        with (app / "Contents/Info.plist").open("rb") as stream:
            declared = plistlib.load(stream).get("LSMinimumSystemVersion")
        if declared != RELEASE_MACOS_TARGET:
            problems.append(f"LSMinimumSystemVersion must be {RELEASE_MACOS_TARGET}, got {declared!r}")
    except (OSError, ValueError, TypeError, AttributeError, plistlib.InvalidFileException) as exc:
        problems.append(f"cannot read deployment policy from Info.plist: {exc}")
    for path in sorted(app.rglob("*")):
        if not is_macho(path):
            continue
        # Read every LC_BUILD_VERSION/LC_VERSION_MIN_MACOSX slice, not just the
        # first architecture of a fat binary. SDK versions do not set minos.
        try:
            if inspector is inspect:
                text = run(["otool", "-l", str(path)])
                targets = re.findall(r"\bminos\s+([0-9.]+)", text)
                targets += re.findall(r"cmd LC_VERSION_MIN_MACOSX\s+cmdsize \d+\s+version ([0-9.]+)", text)
            else:
                value = inspector(path).minos
                targets = [value] if value else []
            if not targets or any(version_key(v) > version_key(RELEASE_MACOS_TARGET) for v in targets):
                problems.append(f"{path.relative_to(app)} minos {targets or 'unknown'} exceeds or cannot certify {RELEASE_MACOS_TARGET}")
        except (OSError, ValueError, PackagingError) as exc:
            problems.append(f"cannot inspect deployment target of {path.relative_to(app)}: {exc}")
    return problems


MCP_BRIDGE_NAME = "mcp-stdio-bridge"
MCP_HEADLESS_NAME = "mcp-headless"
DEV_MCP_MARKERS = (
    b"mcp_dev_read_memory",
    b"mcp_dev_dump_registers",
    b"mcp_dev_mem_search",
    b"mcp_dev_set_pref",
    b"NS_MCP_DEV_TOOLS",
)


def mcp_packaging_problems(
    app: Path,
    inspector: Callable[[Path], MachO] = inspect,
    runner: Callable[..., subprocess.CompletedProcess] = subprocess.run,
) -> list[str]:
    """Verify mcp-stdio-bridge is bundled/clean, mcp-headless is excluded, and no dev-only MCP symbols ship."""
    contents = app / "Contents"
    problems: list[str] = []

    if contents.is_dir():
        for entry in sorted(contents.rglob("*")):
            if entry.name == MCP_HEADLESS_NAME or entry.name.startswith(f"{MCP_HEADLESS_NAME}."):
                problems.append(f"dev/CI binary {entry.relative_to(app)} must not be bundled (#161)")

    bridge = contents / "MacOS" / MCP_BRIDGE_NAME
    if not bridge.is_file() or not os.access(bridge, os.X_OK):
        problems.append(f"no executable {MCP_BRIDGE_NAME} at {bridge.relative_to(app)}")
    else:
        try:
            info = inspector(bridge)
            for ref in info.deps:
                if not is_system(ref):
                    problems.append(f"{bridge.relative_to(app)} links non-system library {ref}")
                if HOMEBREW_PLACEHOLDER_PREFIX in ref or ref.startswith(FORBIDDEN_BUNDLE_PREFIXES):
                    problems.append(f"{bridge.relative_to(app)} references forbidden prefix {ref}")
        except (OSError, ValueError, PackagingError) as exc:
            problems.append(f"cannot inspect dependencies of {bridge.relative_to(app)}: {exc}")

        proc = runner([str(bridge), "--version"], capture_output=True, text=True, env={"PATH": "/usr/bin:/bin"})
        if proc.returncode != 0:
            detail = (proc.stderr or proc.stdout).strip()
            problems.append(
                f"bundled {MCP_BRIDGE_NAME} failed to run: {detail or f'exit {proc.returncode}'}"
            )

    binary_targets: list[Path] = []
    try:
        exe = app_executable(app)
        if exe.is_file():
            binary_targets.append(exe)
    except (OSError, KeyError, ValueError, plistlib.InvalidFileException):
        fallback = contents / "MacOS" / "SheepStation"
        if fallback.is_file():
            binary_targets.append(fallback)
    if bridge.is_file():
        binary_targets.append(bridge)

    for target in binary_targets:
        try:
            raw = target.read_bytes()
        except OSError as exc:
            problems.append(f"cannot read {target.relative_to(app)} for dev-only MCP audit: {exc}")
            continue
        for marker in DEV_MCP_MARKERS:
            if marker in raw:
                problems.append(
                    f"{target.relative_to(app)} contains dev-only MCP marker {marker.decode('ascii', errors='replace')}"
                )
    return problems


def unar_problems(app: Path,
                  runner: Callable[..., subprocess.CompletedProcess] = subprocess.run,
                  inspector: Callable[[Path], MachO] = inspect) -> list[str]:
    """Bundled `unar` must exist, link only system/Frameworks deps, carry its LGPL notice, and run."""
    contents = app / "Contents"
    unar = contents / "MacOS" / UNAR_NAME
    if not unar.is_file() or not os.access(unar, os.X_OK):
        return [f"no executable {UNAR_NAME} at {unar.relative_to(app)}"]
    problems = []
    frameworks = contents / "Frameworks"
    try:
        info = inspector(unar)
        for ref in info.deps:
            if is_system(ref):
                continue
            if not ref.startswith(FRAMEWORK_REF):
                problems.append(f"{unar.relative_to(app)} still links {ref}")
            elif not (frameworks / ref[len(FRAMEWORK_REF):]).is_file():
                problems.append(f"{unar.relative_to(app)} links {ref}, which is not bundled")
    except (OSError, ValueError, PackagingError) as exc:
        problems.append(f"cannot inspect dependencies of {unar.relative_to(app)}: {exc}")

    licences = contents / LICENCE_DIR
    index = licences / LICENCE_INDEX
    if not index.is_file():
        problems.append(f"no licence index at {index.relative_to(app)} for {UNAR_NAME}")
    else:
        text = index.read_text(errors="replace")
        current_dir: str | None = None
        unar_pkg_dir: str | None = None
        for raw_line in text.splitlines():
            if raw_line and not raw_line.startswith(" ") and raw_line.endswith("/"):
                current_dir = raw_line[:-1]
            elif current_dir and raw_line.strip().startswith("Provides:"):
                provided = [item.strip() for item in raw_line.split(":", 1)[1].split(",")]
                if f"MacOS/{UNAR_NAME}" in provided:
                    unar_pkg_dir = current_dir
                    break
        if unar_pkg_dir is None:
            problems.append(f"MacOS/{UNAR_NAME} has no entry in {index.relative_to(app)}")
        else:
            pkg_licences = licences / unar_pkg_dir
            files = ([p for p in pkg_licences.iterdir() if p.is_file() and p.stat().st_size > 0]
                     if pkg_licences.is_dir() else [])
            if not files:
                problems.append(f"no {UNAR_NAME} licence text in {pkg_licences.relative_to(app)}")

    proc = runner([str(unar), "--version"], capture_output=True, text=True, env={"PATH": "/usr/bin:/bin"})
    if proc.returncode != 0:
        detail = (proc.stderr or proc.stdout).strip()
        problems.append(f"bundled {UNAR_NAME} failed to run: {detail or f'exit {proc.returncode}'}")
    return problems


def bundle_macho_problems(app: Path, inspector: Callable[[Path], MachO] = inspect) -> list[str]:
    """Check helper engine, helper/outer dylibs, and all other Mach-Os for un-rewritten deps."""
    problems = []
    contents = app / "Contents"
    binary = contents / HELPER_BINARY_REL
    if not binary.is_file() or not os.access(binary, os.X_OK):
        return [f"no executable engine at {binary}"]
    checked: set[Path] = set()

    def check_closure(executables: list[Path], frameworks: Path) -> None:
        items = executables + (sorted(frameworks.glob("*.dylib")) if frameworks.is_dir() else [])
        for path in items:
            checked.add(path.resolve())
            info = inspector(path)
            if path.parent.name == "Frameworks":
                expected_id = FRAMEWORK_REF + path.name
                if info.own_id != expected_id:
                    problems.append(
                        f"{path.relative_to(app)} has install id {info.own_id!r}, expected {expected_id!r}"
                    )
            for ref in info.deps:
                if is_system(ref):
                    continue
                if not ref.startswith(FRAMEWORK_REF):
                    problems.append(f"{path.relative_to(app)} still links {ref}")
                elif not (frameworks / ref[len(FRAMEWORK_REF):]).is_file():
                    problems.append(f"{path.relative_to(app)} links {ref}, which is not bundled")

    helper_execs = [binary]
    for spec in HOST_SERVICE_HELPERS:
        candidate = contents / spec.bundle_rel
        if candidate.is_file():
            helper_execs.append(candidate)
    check_closure(helper_execs, contents / HELPER_FRAMEWORKS_REL)
    check_closure([], contents / "Frameworks")
    unar_path = (contents / "MacOS" / UNAR_NAME).resolve()
    checked.add(unar_path)
    for path in sorted(app.rglob("*")):
        if not is_macho(path) or path.resolve() in checked:
            continue
        info = inspector(path)
        refs = list(info.deps) + ([info.own_id] if info.own_id else [])
        for ref in refs:
            if HOMEBREW_PLACEHOLDER_PREFIX in ref or ref.startswith(FORBIDDEN_BUNDLE_PREFIXES):
                problems.append(f"{path.relative_to(app)} still references {ref}")
    return problems


# --- SheepSSL (#3757) ------------------------------------------------------------------------
#
# WHY. Release builds ship the SheepSSL HTTPS bridge (#3725, #3749). `build-release.sh` configures
# the engine `--with-sheepssl=PREFIX`, which links GnuTLS 3.8.14 (with our resumption patch),
# nettle/hogweed, libtasn1 and gmp into `SheepShaver` STATICALLY, from a prefix built for the
# release deployment target. Static linking means no dylib and no Homebrew keg, so `plan_closure`
# and `collect_licences` never see these four libraries. Their notices and corresponding source
# therefore come from the pinned upstream tarballs that the stack was compiled from.
#
# Single source of truth for the pins: `SheepShaver/src/sheepssl/build-gnutls.sh` (versions,
# SHA-256 values, URLs). It is parsed here rather than copied, so a version bump there cannot
# leave the shipped notices naming the old tarball. Each tarball is re-hashed before use.
#
# Licence choice (recorded on #3740): GnuTLS and libtasn1 are LGPL-2.1-or-later; gmp and nettle
# are dual-licensed and we take their GPL-2.0-or-later option, so the engine stays
# GPL-2.0-or-later. GnuTLS is configured `--with-included-unistring`; that copy of libunistring is
# LGPL-3.0-or-later OR GPL-2.0-or-later, and the GPL-2.0-or-later option is taken too (its text
# is gmp's and nettle's COPYINGv2).
#
# OpenSSL & VNC: engine-side VNC has been removed (#3813, #3815), so neither
# `libvncserver` nor OpenSSL enters the bundle (#3740). `sheepssl_problems` checks that the
# engine itself defines no OpenSSL symbol and links no libssl/libcrypto or GnuTLS-stack dylib,
# while `gplv2_licence_problems` enforces zero libvncserver/libssl/libcrypto across every Mach-O
# in the app bundle. What `sheepssl_problems` does NOT establish: that the static archives were
# built for the release target. That is `sheepssl_prefix_problems`, run on the prefix by
# build-release.sh and again at staging time when packaging the checkout's own build.

# Added by `user_strings_unix.cpp` only under ENABLE_SHEEPSSL (#3754); the app reads the same
# prefixes (core/src/engine_identity.rs) to offer the tri-state setting and report what
# Automatic currently does.
SHEEPSSL_CAPABILITY = b"NewSheep-Engine-Capability/sheepssl/2"
SHEEPSSL_AUTO_MARKERS = (
    b"NewSheep-Engine-SheepSSL-Auto/on\0",
    b"NewSheep-Engine-SheepSSL-Auto/off\0",
)
# The HTML simplifier's pair (#47), added beside the SheepSSL markers under the same
# ENABLE_SHEEPSSL: without it the app greys "Simplify modern web pages" on every Mac.
SHEEPSSL_SIMPLIFY_CAPABILITY = b"NewSheep-Engine-Capability/sheepssl-simplify/1"
SHEEPSSL_SIMPLIFY_AUTO_MARKERS = (
    b"NewSheep-Engine-SheepSSL-Simplify-Auto/on\0",
    b"NewSheep-Engine-SheepSSL-Simplify-Auto/off\0",
)
# Unlike the SheepSSL Auto marker (reported only), a release engine must say Simplify-Auto/on:
# the maintainer decision on #47 is that simplification ships on by default, so an engine built
# with SHEEPSSL_SIMPLIFY_PRODUCT_DEFAULT_ON 0 is a mistaken release, not a variant.
SIMPLIFY_AUTO_OFF_REFUSAL = ("carries NewSheep-Engine-SheepSSL-Simplify-Auto/off; release builds ship "
                             "the simplifier on by default (#47, SHEEPSSL_SIMPLIFY_PRODUCT_DEFAULT_ON 1). "
                             "Rebuild with tools/build-release.sh.")
SHEEPSSL_SRC_DIR = REPO_ROOT / "SheepShaver" / "src" / "sheepssl"
SHEEPSSL_BUILD_SCRIPT = SHEEPSSL_SRC_DIR / "build-gnutls.sh"
SHEEPSSL_PATCH = SHEEPSSL_SRC_DIR / "gnutls-sslv2-hello-resume.patch"
SHEEPSSL_DEPS_ROOT_ENV = "SHEEPSSL_DEPS_ROOT"  # the same variable configure.ac reads
SHEEPSSL_ARCHIVES = ("libgnutls.a", "libhogweed.a", "libnettle.a", "libtasn1.a", "libgmp.a")
SHEEPSSL_STAMP = "share/sheepssl-deps.stamp"            # written by build-gnutls.sh
SHEEPSSL_RELEASE_STAMP = "share/sheepssl-release.stamp"  # written by build-release.sh
SHEEPSSL_NOTICE_DIR = "sheepssl"
# A dylib of the SheepSSL stack anywhere in the engine's closure means it was not linked statically.
SHEEPSSL_DYLIB = re.compile(r"(^|/)lib(gnutls|gnutlsxx|nettle|hogweed|tasn1|gmp)[.\d-]*\.dylib$")
OPENSSL_DYLIB = re.compile(r"(^|/)lib(ssl|crypto)[.\d-]*\.dylib$")
# Symbol families only OpenSSL (or a fork) defines; GnuTLS's own are gnutls_*.
OPENSSL_SYMBOL = re.compile(r"^_(SSL|EVP|X509|OPENSSL|CRYPTO|BIO)_")
# (licence taken, licence(s) offered upstream, text file that must ship for the option taken)
SHEEPSSL_LICENCE_TERMS = {
    "gnutls": ("LGPL-2.1-or-later", "LGPL-2.1-or-later (library); tools GPL-3.0-or-later",
               "COPYING.LESSERv2"),
    "libtasn1": ("LGPL-2.1-or-later", "LGPL-2.1-or-later (library); tools GPL-3.0-or-later",
                 "COPYING.LESSERv2"),
    "nettle": ("GPL-2.0-or-later", "GPL-2.0-or-later OR LGPL-3.0-or-later", "COPYINGv2"),
    "gmp": ("GPL-2.0-or-later", "LGPL-3.0-or-later OR GPL-2.0-or-later", "COPYINGv2"),
}
# Top-level licence texts in an upstream tarball (`gmp-6.3.0/COPYINGv2`, `gnutls-3.8.14/COPYING`).
TARBALL_LICENCE = re.compile(r"^[^/]+/((?:COPYING|LICENSE)[A-Za-z0-9._-]*)$")


@dataclass(frozen=True)
class SheepSSLSource:
    """One pinned upstream tarball of the static SheepSSL stack (from build-gnutls.sh)."""
    name: str
    version: str
    url: str
    sha256: str

    @property
    def tarball(self) -> str:
        return self.url.rsplit("/", 1)[1]

    @property
    def notice_dir(self) -> str:
        return f"{self.name}-{self.version}"

    @property
    def terms(self) -> tuple[str, str, str]:
        return SHEEPSSL_LICENCE_TERMS[self.name]


def has_sheepssl_capability(path: Path) -> bool:
    return (SHEEPSSL_CAPABILITY + b"\0") in path.read_bytes()


def _auto_state(data: bytes, markers: tuple[bytes, bytes]) -> str | None:
    has_on = markers[0] in data
    has_off = markers[1] in data
    if has_on == has_off:
        return None
    return "on" if has_on else "off"


def sheepssl_auto_state(path: Path) -> str | None:
    """'on' or 'off' from the engine's SheepSSL-Auto marker, or None if missing/ambiguous."""
    return _auto_state(path.read_bytes(), SHEEPSSL_AUTO_MARKERS)


def sheepssl_simplify_state(path: Path) -> str | None:
    """#47: the simplifier's Automatic default ('on'/'off') when the engine carries its
    capability marker and exactly one Simplify-Auto marker; None otherwise."""
    data = path.read_bytes()
    if (SHEEPSSL_SIMPLIFY_CAPABILITY + b"\0") not in data:
        return None
    return _auto_state(data, SHEEPSSL_SIMPLIFY_AUTO_MARKERS)


def sheepssl_sources(script: Path = SHEEPSSL_BUILD_SCRIPT) -> list[SheepSSLSource]:
    """The four pinned tarballs, parsed from build-gnutls.sh's `X_VER=`/`X_SHA256=`/`fetch` lines."""
    try:
        text = script.read_text()
    except OSError as error:
        raise PackagingError(f"cannot read the SheepSSL dependency pins from {script}: {error}")
    values = dict(re.findall(r"^([A-Z0-9]+_(?:VER|SHA256))=(\S+)$", text, re.M))
    sources = []
    for raw_url, key in re.findall(r'^fetch "(\S+)" \$([A-Z0-9]+)_SHA256\b', text, re.M):
        version, sha = values.get(f"{key}_VER"), values.get(f"{key}_SHA256")
        url = re.sub(r"\$([A-Z0-9]+_VER)", lambda m: values.get(m.group(1), m.group(0)), raw_url)
        tarball = url.rsplit("/", 1)[1]
        match = re.fullmatch(rf"(.+)-{re.escape(version or '?')}\.tar\.(?:gz|xz|bz2)", tarball)
        if not (version and sha and re.fullmatch(r"[0-9a-f]{64}", sha) and match and "$" not in url):
            raise PackagingError(f"{script}: cannot read the pin for {key} ({raw_url})")
        sources.append(SheepSSLSource(match.group(1), version, url, sha))
    names = sorted(s.name for s in sources)
    if names != sorted(SHEEPSSL_LICENCE_TERMS):
        raise PackagingError(f"{script} fetches {names}; package-release.py records licence terms "
                             f"for {sorted(SHEEPSSL_LICENCE_TERMS)}. Update SHEEPSSL_LICENCE_TERMS "
                             "(and the notice on #3740) when the stack changes.")
    return sources


def sheepssl_deps_root(environ: Mapping[str, str] = os.environ) -> Path:
    override = environ.get(SHEEPSSL_DEPS_ROOT_ENV, "").strip()
    return Path(override) if override else Path.home() / "Library/Caches/SheepStation/sheepssl-deps"


def sheepssl_tarballs(sources: list[SheepSSLSource], download_dir: Path) -> dict[str, Path]:
    """name -> checked tarball. Refuse a missing or altered one (it is the notice and source)."""
    found, problems = {}, []
    for source in sources:
        path = download_dir / source.tarball
        if not path.is_file():
            problems.append(f"{path} is missing")
        elif (actual := sha256_of(path)) != source.sha256:
            problems.append(f"{path}: sha256 {actual} is not the pinned {source.sha256}")
        else:
            found[source.name] = path
    if problems:
        raise PackagingError("SheepSSL source tarballs (build-gnutls.sh downloads them; run "
                             "tools/build-release.sh, or pass --sheepssl-sources DIR):\n  "
                             + "\n  ".join(problems))
    return found


def archive_targets(path: Path) -> list[str]:
    """Every minos / LC_VERSION_MIN_MACOSX in a static archive (one per member object)."""
    text = run(["otool", "-l", str(path)])
    return (re.findall(r"\bminos\s+([0-9.]+)", text)
            + re.findall(r"cmd LC_VERSION_MIN_MACOSX\s+cmdsize \d+\s+version ([0-9.]+)", text))


def expected_sheepssl_stamp(script: Path = SHEEPSSL_BUILD_SCRIPT) -> str:
    return run(["sh", str(script), "--expected-stamp"]).strip()


def sheepssl_prefix_problems(prefix: Path, expected_stamp: str,
                             targets: Callable[[Path], list[str]] = archive_targets
                             ) -> tuple[list[str], str]:
    """(problems, summary) for a SheepSSL prefix the release engine links.

    The stamp proves the pinned versions and patch; the per-member minos proves the archives were
    compiled for the release floor. A prefix built for the host OS (e.g. minos 27.0 on a macOS 27
    build Mac) links without error but would carry newer-OS code into a 26.2 engine.
    """
    problems = []
    stamp = prefix / SHEEPSSL_STAMP
    actual = stamp.read_text().strip() if stamp.is_file() else None
    if actual != expected_stamp:
        problems.append(f"{stamp}: {'missing' if actual is None else repr(actual)}, expected "
                        f"{expected_stamp!r}")
    members, newest = 0, "0"
    for name in SHEEPSSL_ARCHIVES:
        archive = prefix / "lib" / name
        if not archive.is_file():
            problems.append(f"{archive} is missing")
            continue
        found = targets(archive)
        if not found:
            problems.append(f"{archive}: no minos recorded, cannot certify {RELEASE_MACOS_TARGET}")
            continue
        members += len(found)
        top = max(found, key=version_key)
        newest = max(newest, top, key=version_key)
        if version_key(top) > version_key(RELEASE_MACOS_TARGET):
            over = sum(1 for v in found if version_key(v) > version_key(RELEASE_MACOS_TARGET))
            problems.append(f"{archive}: {over} of {len(found)} object(s) have minos up to {top}, "
                            f"above the release floor {RELEASE_MACOS_TARGET}")
    release = prefix / SHEEPSSL_RELEASE_STAMP
    provenance = release.read_text().strip() if release.is_file() else "no release stamp"
    return problems, (f"{members} object(s) in {len(SHEEPSSL_ARCHIVES)} archives, newest minos "
                      f"{newest}; {provenance}")


def linked_sheepssl_prefix(makefile: Path) -> Path | None:
    """The prefix a configured checkout links SheepSSL from (`SHEEPSSL_CPPFLAGS = -I<prefix>/include`)."""
    try:
        text = makefile.read_text(errors="replace")
    except OSError:
        return None
    match = re.search(r"^SHEEPSSL_CPPFLAGS = -I(\S+)/include\s*$", text, re.M)
    return Path(match.group(1)) if match else None


def stage_sheepssl_licences(sources: list[SheepSSLSource], tarballs: dict[str, Path],
                            stage_dir: Path, release_tag: str | None = None,
                            patch: Path = SHEEPSSL_PATCH,
                            script: Path = SHEEPSSL_BUILD_SCRIPT) -> dict[str, Path]:
    """Ship each SheepSSL library's upstream licence texts, the GnuTLS patch and the build script.

    Call AFTER `stage_licences` (it writes the index this appends to). The texts are the tarball's
    own top-level COPYING*/LICENSE* files; the text for the option taken must be among them.
    """
    root = stage_dir / "Licenses"
    index = root / LICENCE_INDEX
    if not index.is_file():
        raise PackagingError(f"stage_licences must run first: no {index}")
    staged: dict[str, Path] = {}
    scratch = stage_dir / ".sheepssl-licences"
    if scratch.exists():
        shutil.rmtree(scratch)
    for source in sources:
        target_dir = root / source.notice_dir
        if target_dir.exists():
            raise PackagingError(f"Licenses/{source.notice_dir}/ already holds a bundled keg's notice; "
                                 "SheepSSL's static copy would overwrite it")
        tarball = tarballs[source.name]
        members = [m for m in run(["tar", "-tf", str(tarball)]).splitlines() if TARBALL_LICENCE.match(m)]
        names = [TARBALL_LICENCE.match(m).group(1) for m in members]
        taken, _, required = source.terms
        if required not in names:
            raise PackagingError(f"{tarball.name} has no top-level {required} (the {taken} text); "
                                 f"found {names or 'no licence files'}")
        extract_tar(tarball, scratch, members)
        target_dir.mkdir(parents=True)
        for member, name in zip(members, names):
            target = target_dir / name
            shutil.copyfile(scratch / member, target)
            target.chmod(0o644)
            staged[f"{LICENCE_DIR}/{source.notice_dir}/{name}"] = target
    if scratch.exists():
        shutil.rmtree(scratch)
    own = root / SHEEPSSL_NOTICE_DIR
    own.mkdir(parents=True, exist_ok=True)
    for extra in (patch, script):
        if not extra.is_file():
            raise PackagingError(f"SheepSSL corresponding source is missing: {extra}")
        target = own / extra.name
        shutil.copyfile(extra, target)
        target.chmod(0o644)
        staged[f"{LICENCE_DIR}/{SHEEPSSL_NOTICE_DIR}/{extra.name}"] = target
    lines = [
        f"SheepSSL (statically linked into Contents/{HELPER_BINARY_REL})",
        "------------------------------------------------------------",
        "The SheepSSL HTTPS bridge links these libraries statically, built from the upstream",
        "release tarballs below (pinned by SHA-256 in sheepssl/build-gnutls.sh). Each directory",
        "holds the licence texts from that tarball.",
        "",
    ]
    for source in sources:
        taken, offered, required = source.terms
        lines += [f"{source.notice_dir}/",
                  f"  Provides: MacOS/{BINARY_NAME} (static)",
                  f"  Licence taken: {taken} ({required}); upstream: {offered}",
                  f"  Files: {', '.join(sorted(p.rsplit('/', 1)[1] for p in staged if p.startswith(f'{LICENCE_DIR}/{source.notice_dir}/')))}",
                  f"  Upstream source: {source.url}",
                  f"  SHA-256: {source.sha256}",
                  ""]
    lines += [
        f"{SHEEPSSL_NOTICE_DIR}/",
        f"  {SHEEPSSL_PATCH.name}: our change to GnuTLS (SSLv2-format hello session",
        "  resumption); build-gnutls.sh: the exact configure and build steps used.",
        "  GnuTLS's bundled libunistring (--with-included-unistring) is LGPL-3.0-or-later OR",
        "  GPL-2.0-or-later; the GPL-2.0-or-later option is taken (text: COPYINGv2).",
        "",
        "SheepSSL corresponding source: the four tarballs above, unmodified except GnuTLS, to which",
        f"{SHEEPSSL_PATCH.name} is applied, built by build-gnutls.sh; both files are in the",
        f"{SHEEPSSL_NOTICE_DIR}/ folder here and under SheepShaver/src/sheepssl/ in the source",
        "repository at the release tag named above. The release also attaches",
        f"SheepStation-{release_tag or '<tag>'}-sheepssl-sources.tar, holding these tarballs, their",
        "signatures where checked, the patch and the script.",
        "",
    ]
    with index.open("a") as handle:
        handle.write("\n".join(lines))
    return staged


def write_sheepssl_source_archive(out_dir: Path, release_tag: str, sources: list[SheepSSLSource],
                                  tarballs: dict[str, Path], patch: Path = SHEEPSSL_PATCH,
                                  script: Path = SHEEPSSL_BUILD_SCRIPT) -> Path:
    """`SheepStation-<tag>-sheepssl-sources.tar` beside the app, for the release page.

    The GPL source offer for the statically linked gmp/nettle (and LGPL GnuTLS/libtasn1 with our
    patch) should not depend on upstream mirrors staying up; this tar is the copy we publish.
    Uploading it is a release step (README); this function only writes it.
    """
    import tarfile
    archive = out_dir / f"SheepStation-{release_tag}-sheepssl-sources.tar"
    sums = "".join(f"{s.sha256}  {s.tarball}\n" for s in sources)
    sums += f"{sha256_of(patch)}  {patch.name}\n{sha256_of(script)}  {script.name}\n"
    sums_path = out_dir / ".sheepssl-SHA256SUMS"
    sums_path.write_text(sums)
    prefix = archive.name.removesuffix(".tar")
    with tarfile.open(archive, "w", format=tarfile.PAX_FORMAT) as tar:
        for source in sources:
            tar.add(tarballs[source.name], arcname=f"{prefix}/{source.tarball}")
            signature = tarballs[source.name].with_name(source.tarball + ".sig")
            if signature.is_file():
                tar.add(signature, arcname=f"{prefix}/{signature.name}")
        tar.add(patch, arcname=f"{prefix}/{patch.name}")
        tar.add(script, arcname=f"{prefix}/{script.name}")
        tar.add(sums_path, arcname=f"{prefix}/SHA256SUMS")
    sums_path.unlink()
    return archive


def defined_symbols(path: Path) -> list[str]:
    """External and local symbols the file itself defines (`nm -U -j`)."""
    return run(["nm", "-U", "-j", str(path)]).split()


def sheepssl_problems(app: Path, inspector: Callable[[Path], MachO] = inspect,
                      symbols: Callable[[Path], list[str]] = defined_symbols,
                      sources: list[SheepSSLSource] | None = None) -> list[str]:
    """The bundled engine must carry SheepSSL, statically, adding no OpenSSL, with its notices."""
    contents = app / "Contents"
    binary = contents / HELPER_BINARY_REL
    rel = binary.relative_to(app)
    problems = []
    if not has_sheepssl_capability(binary):
        problems.append(f"{rel} lacks the SheepSSL capability marker ({SHEEPSSL_CAPABILITY.decode()}); "
                        "it was built without --with-sheepssl (build-release.sh, #3757)")
    if sheepssl_auto_state(binary) is None:
        problems.append(f"{rel} lacks a unique SheepSSL Automatic-default marker "
                        "(NewSheep-Engine-SheepSSL-Auto/on|off)")
    simplify_state = sheepssl_simplify_state(binary)
    if simplify_state is None:
        problems.append(f"{rel} lacks the HTML simplifier markers "
                        f"({SHEEPSSL_SIMPLIFY_CAPABILITY.decode()} and one "
                        "NewSheep-Engine-SheepSSL-Simplify-Auto/on|off, #47)")
    elif simplify_state != "on":
        problems.append(f"{rel} {SIMPLIFY_AUTO_OFF_REFUSAL}")
    try:
        deps = inspector(binary).deps
    except (OSError, PackagingError) as exc:
        deps = []
        problems.append(f"cannot inspect dependencies of {rel}: {exc}")
    for ref in deps:
        if SHEEPSSL_DYLIB.search(ref):
            problems.append(f"{rel} links {ref}: SheepSSL's GnuTLS stack must be static")
        if OPENSSL_DYLIB.search(ref):
            problems.append(f"{rel} links OpenSSL ({ref}); release builds must carry zero OpenSSL (#3740)")
    for fw_rel in ("Frameworks", HELPER_FRAMEWORKS_REL):
        frameworks = contents / fw_rel
        for dylib in sorted(frameworks.glob("*.dylib")) if frameworks.is_dir() else []:
            if SHEEPSSL_DYLIB.search(dylib.name):
                problems.append(f"{fw_rel}/{dylib.name} is bundled: SheepSSL's GnuTLS stack must be static")
    try:
        names = symbols(binary)
    except (OSError, PackagingError) as exc:
        names = None
        problems.append(f"cannot list symbols of {rel}: {exc}")
    if names is not None:
        if not any(n.startswith("_gnutls_") for n in names):
            problems.append(f"{rel} defines no gnutls_* symbol, so static GnuTLS cannot be shown "
                            "(stripped, or built without SheepSSL)")
        openssl = sorted(n for n in names if OPENSSL_SYMBOL.match(n))
        if openssl:
            problems.append(f"{rel} defines {len(openssl)} OpenSSL symbol(s) (e.g. {openssl[0]}); "
                            "SheepSSL must add no OpenSSL")
    licences = contents / LICENCE_DIR
    index = licences / LICENCE_INDEX
    text = index.read_text(errors="replace") if index.is_file() else ""
    try:
        sources = sources if sources is not None else sheepssl_sources()
    except PackagingError as exc:
        return problems + [str(exc)]
    for source in sources:
        required = source.terms[2]
        if not (licences / source.notice_dir / required).is_file():
            problems.append(f"no {source.name} licence at {LICENCE_DIR}/{source.notice_dir}/{required}")
        if f"{source.notice_dir}/" not in text:
            problems.append(f"{LICENCE_DIR}/{LICENCE_INDEX} has no entry for {source.notice_dir}/")
    if not (licences / SHEEPSSL_NOTICE_DIR / SHEEPSSL_PATCH.name).is_file():
        problems.append(f"no GnuTLS patch at {LICENCE_DIR}/{SHEEPSSL_NOTICE_DIR}/{SHEEPSSL_PATCH.name}")
    return problems


# --- Guest Tools disc (#3757) ------------------------------------------------------------------
#
# WHY. SheepStation inserts a "Guest Tools" disc into a running Mac: a general package of things
# installed into the guest, listed in SheepShaver/tools/guest-tools/guest-tools.json. Its first
# component installs the SheepSSL CA through #3755's "Install Certificate" program, a PowerPC
# Retro68 build. Users must need neither Docker nor hfsutils, so build-release.sh builds the
# program (pinned Retro68 image, or a cached build given by NS_GUEST_TOOLS_LAUNCHER) and the
# disc *template* (`make-guest-tools-disc.py --release-bundle`), and this step ships that bundle as
# Contents/Resources/guest-tools. The app writes this host's CA into the template's zero
# placeholders at run time (guest_tools.rs). The program's runtime notice ships beside the others.

GUEST_TOOLS_DIR = "Resources/guest-tools"
GUEST_TOOLS_LICENCE_DIR = f"{LICENCE_DIR}/guest-tools"
DEFAULT_GUEST_TOOLS_BUNDLE = REPO_ROOT / "SheepShaver" / "build" / "guest-tools" / "bundle"
GUEST_TOOLS_SHIPPED = ("guest-tools.json", "guest-tools-bundle.json")
GUEST_TOOLS_NOTICE = "launcher-NOTICE.txt"
# Programs built in SheepStation-Apps: their own notice, plus the record that pins it (checked
# here, not shipped, because its commit may predate a squash merge; the index names the lock's).
GUEST_APPS_NOTICE = "guest-apps-NOTICE.txt"
GUEST_APPS_RECORD = "guest-apps-bundle.json"
GUEST_APPS_ATTRIBUTION = ("SheepStation-Apps", "libretrocrt", "libgcc", "newlib",
                          "GCC Runtime Library Exception")
GUEST_TOOLS_BUILDER = REPO_ROOT / "SheepShaver" / "tools" / "make-guest-tools-disc.py"


def _guest_tools_builder():
    """make-guest-tools-disc.py as a module: one manifest validator and one image reader."""
    spec = importlib.util.spec_from_file_location("make_guest_tools_disc", GUEST_TOOLS_BUILDER)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def guest_apps_problems(bundle: Path) -> list[str]:
    """The SheepStation-Apps notice must be the locked bundle's and name its toolchain."""
    apps = _guest_tools_builder().guest_apps
    try:
        record = apps.check_manifest((bundle / GUEST_APPS_RECORD).read_bytes(), apps.read_lock())
    except (OSError, ValueError) as exc:
        return [f"Guest Tools {GUEST_APPS_RECORD}: {exc}"]
    notice = (bundle / GUEST_APPS_NOTICE).read_bytes()
    if apps.sha(notice) != record["files"][apps.NOTICE]:
        return [f"Guest Tools {GUEST_APPS_NOTICE} is not the notice pinned by {apps.LOCK.name}"]
    revision = record["toolchain"].rsplit(":", 1)[-1]
    text = notice.decode(errors="replace")
    return [f"Guest Tools {GUEST_APPS_NOTICE} lacks {required!r} attribution"
            for required in (*GUEST_APPS_ATTRIBUTION, revision) if required not in text]


def guest_tools_bundle_problems(bundle: Path, require_notice: bool = True) -> list[str]:
    """What is wrong with a Guest Tools bundle directory; [] when it is shippable.

    Checks the record against the manifest and the template bytes, that the template holds every
    manifest file (the launcher included, with its type/creator) at its folder path, and that
    every host-generated file is still an all-zero placeholder: a template that already carries a
    CA (this build host's) must never ship.
    """
    import hashlib
    import io
    problems: list[str] = []
    names = GUEST_TOOLS_SHIPPED
    if require_notice:
        names += (GUEST_TOOLS_NOTICE, GUEST_APPS_NOTICE, GUEST_APPS_RECORD)
    missing = [n for n in names if not (bundle / n).is_file()]
    if missing:
        return [f"Guest Tools bundle {bundle} lacks {', '.join(missing)} "
                "(make -C SheepShaver guest-tools-launcher, then "
                "python3 SheepShaver/tools/make-guest-tools-disc.py --release-bundle)"]
    if require_notice:
        notice_text = (bundle / GUEST_TOOLS_NOTICE).read_text(errors="replace")
        for required in ("Isaac Braud", "SheepRazor", "GPL-2.0-or-later"):
            if required not in notice_text:
                problems.append(f"Guest Tools {GUEST_TOOLS_NOTICE} lacks {required!r} attribution")
        problems += guest_apps_problems(bundle)
    gt = _guest_tools_builder()
    try:
        manifest = gt.load_manifest(bundle / "guest-tools.json")
    except gt.ManifestError as exc:
        return [f"Guest Tools manifest: {exc}"]
    try:
        record = json.loads((bundle / "guest-tools-bundle.json").read_text())
    except json.JSONDecodeError as exc:
        return [f"Guest Tools bundle record is not JSON: {exc}"]
    if record.get("schema") != gt.BUNDLE_SCHEMA:
        problems.append(f"Guest Tools bundle record schema is not {gt.BUNDLE_SCHEMA}")
    manifest_bytes = (bundle / "guest-tools.json").read_bytes()
    if record.get("manifest_sha256") != hashlib.sha256(manifest_bytes).hexdigest():
        problems.append("Guest Tools bundle record does not match its manifest")
    if record.get("disc_version") != manifest["disc_version"] or record.get("components") != {
            c["id"]: c["version"] for c in manifest["components"]}:
        problems.append("Guest Tools bundle record versions do not match its manifest")
    template_name = str(record.get("template", ""))
    template = bundle / template_name
    if not template_name or "/" in template_name or not template.is_file():
        return problems + [f"Guest Tools template {template_name!r} is missing"]
    disc = template.read_bytes()
    if record.get("template_sha256") != hashlib.sha256(disc).hexdigest():
        problems.append("Guest Tools template does not match its bundle record")
    wanted_artifacts = gt.known_artifacts(manifest)
    artifacts = record.get("artifacts")
    if not isinstance(artifacts, dict):
        return problems + ["Guest Tools bundle artifacts must be a mapping"]
    if set(artifacts) != wanted_artifacts:
        return problems + [f"Guest Tools bundle artifacts missing {sorted(wanted_artifacts - set(artifacts))}, "
                           f"unexpected {sorted(set(artifacts) - wanted_artifacts)}"]
    if any(not isinstance(value, str) or not re.fullmatch(r"[0-9a-f]{64}", value)
           for value in artifacts.values()):
        return problems + ["Guest Tools bundle artifacts must include one SHA-256 per manifest program"]
    digest = gt.compute_tools_digest(manifest, artifacts)
    if record.get("tools_digest") != digest:
        problems.append("Guest Tools bundle tools_digest does not match the manifest and artifacts")
    try:
        from sheeplib import hfs  # SheepShaver/tools is on sys.path once the builder loaded
        vol = hfs.HfsVolume(io.BytesIO(disc), base=gt.apm_hfs_base(disc))
        files, _folders = vol.catalog_records()
        by_path = {vol.path_of(r): r for r in files}
    except (Exception, SystemExit) as exc:  # the reader raises HfsError; apm_hfs_base exits
        return problems + [f"Guest Tools template is not a readable APM+HFS disc: {exc}"]
    # A bundle can be internally consistent yet contain another APPL/NSGT
    # program. Trust this checkout's slot mapping and reviewed payloads,
    # independently of the supplied template and its self-reported digests.
    try:
        if manifest != gt.load_manifest(gt.DEFAULT_MANIFEST):
            return problems + ["Guest Tools manifest differs from the release source"]
        pins = gt.release_forks()
    except (OSError, ValueError) as exc:
        return problems + [f"Cannot validate Guest Tools fork lock: {exc}"]

    def check_forks(rec, artifact):
        try:
            actual = gt.fork_hashes(vol.read_fork(rec), vol.read_fork(rec, resource=True))
        except hfs.HfsError as exc:
            problems.append(f"Cannot read Guest Tools {artifact}: {exc}")
            return
        if actual != pins[artifact]:
            problems.append(f"Guest Tools fork mismatch for {artifact}")

    if vol.volname != manifest["volume_name"]:
        problems.append(f"Guest Tools template volume is {vol.volname!r}, "
                        f"not {manifest['volume_name']!r}")
    for rec in files:
        if rec.ftype == b"shlb" or rec.name.lower() == "opengllibrary":
            problems.append(
                f"Guest Tools template bundles forbidden library {':'.join(vol.path_of(rec))} "
                "(Apple OpenGLLibrary or shlb binaries must never ship)"
            )
    if any("wizard_entry" in c for c in manifest["components"]):
        index_rec = by_path.get((gt.WIZARD_INDEX,))
        if index_rec is None or index_rec.ftype + index_rec.creator != b"TEXTttxt":
            problems.append(f"Guest Tools template lacks {gt.WIZARD_INDEX} (TEXT/ttxt)")
        else:
            # Setup launches the folder and entry named in this index. Even
            # intact programs can run under the wrong label if a row is stale.
            try:
                if vol.read_fork(index_rec) != gt.wizard_index(manifest, digest):
                    problems.append("Guest Tools wizard index differs from the release manifest")
            except hfs.HfsError as exc:
                problems.append(f"Cannot read Guest Tools wizard index: {exc}")
    wizard = manifest.get("wizard")
    if wizard is not None:
        wpath = (wizard["name"],)
        wrec = by_path.get(wpath)
        wcode = (wizard["type"] + wizard["creator"]).encode("mac_roman")
        if wrec is None or wrec.ftype + wrec.creator != wcode:
            problems.append(f"Guest Tools template lacks {wizard['name']} "
                            f"({wizard['type']}/{wizard['creator']})")
        elif wrec.rlen == 0:
            problems.append(f"Guest Tools template {wizard['name']} has no resource fork; "
                            "the wizard program was not built into it")
        else:
            check_forks(wrec, wizard["artifact"])
        if manifest["disc_version"] >= 9 and wizard["artifact"] == "setup-guest-tools":
            # The ordinary disc must never auto-launch. Only the verified wrapper
            # variant opts in, and its short target must be the same application.
            base = gt.apm_hfs_base(disc)
            hidden = by_path.get(("Start Setup",))
            if any(disc[base + 106:base + 122]):
                problems.append("Guest Tools template has a nonempty AutoStart slot")
            if (not hidden or not wrec or not hidden.fd_flags & 0x4000
                    or hidden.ftype + hidden.creator != wcode
                    or any(vol.read_fork(hidden, resource=r) != vol.read_fork(wrec, resource=r)
                           for r in (False, True))):
                problems.append("Guest Tools template needs a hidden Start Setup copy of the wizard")
    for component in manifest["components"]:
        for entry in component["files"]:
            path = (component["folder"], entry["name"])
            rec = by_path.get(path)
            code = (entry["type"] + entry["creator"]).encode("mac_roman")
            if rec is None or rec.ftype + rec.creator != code:
                problems.append(f"Guest Tools template lacks {':'.join(path)} "
                                f"({entry['type']}/{entry['creator']})")
                continue
            if "host" in entry:
                body = vol.read_fork(rec)
                if rec.dlen != entry["reserve_bytes"] or any(body):
                    problems.append(f"Guest Tools template {':'.join(path)} is not an untouched "
                                    "placeholder (a host's CA must never ship)")
            elif "artifact" in entry and rec.rlen == 0:
                problems.append(f"Guest Tools template {':'.join(path)} has no resource fork; "
                                "the program was not built into it")
            elif "artifact" in entry:
                check_forks(rec, entry["artifact"])
    return problems


def stage_guest_tools(bundle: Path, stage_dir: Path) -> dict[str, Path]:
    """Stage the Guest Tools bundle and its program notice for the tauri overlay.

    Call AFTER `stage_licences` (it writes the index this appends to).
    """
    problems = guest_tools_bundle_problems(bundle)
    if problems:
        raise PackagingError("Guest Tools: " + "; ".join(problems))
    index = stage_dir / "Licenses" / LICENCE_INDEX
    if not index.is_file():
        raise PackagingError(f"stage_licences must run first: no {index}")
    record = json.loads((bundle / "guest-tools-bundle.json").read_text())
    target = stage_dir / "guest-tools"
    if target.exists():
        shutil.rmtree(target)
    target.mkdir(parents=True)
    staged: dict[str, Path] = {}
    for name in (*GUEST_TOOLS_SHIPPED, record["template"]):
        shutil.copyfile(bundle / name, target / name)
        (target / name).chmod(0o644)
        staged[f"{GUEST_TOOLS_DIR}/{name}"] = target / name
    notice_dir = stage_dir / "Licenses" / "guest-tools"
    notice_dir.mkdir(parents=True, exist_ok=True)
    for source, name in ((GUEST_TOOLS_NOTICE, "NOTICE.txt"),
                         (GUEST_APPS_NOTICE, GUEST_APPS_NOTICE)):
        shutil.copyfile(bundle / source, notice_dir / name)
        (notice_dir / name).chmod(0o644)
        staged[f"{GUEST_TOOLS_LICENCE_DIR}/{name}"] = notice_dir / name
    apps_lock = _guest_tools_builder().guest_apps.read_lock()
    with index.open("a") as handle:
        handle.write("\n".join([
            "Guest Tools disc",
            "----------------",
            "guest-tools/",
            f"  Provides: Contents/{GUEST_TOOLS_DIR} (the disc SheepStation puts in a running Mac)",
            "  The disc's helper programs are SheepStation's own code (GPL-2.0-or-later), built",
            "  with Retro68. The opt-in Hosted OpenGL setup helpers embed the SheepRazor v0.2.2",
            "  PowerPC CFM guest OpenGL shim by Isaac Braud (GPL-2.0-or-later; zero Apple binaries",
            "  are bundled). NOTICE.txt names SheepRazor v0.2.2 and the Retro68, libgcc and newlib",
            "  runtime pieces linked into the helpers (GPL-3.0-or-later with the GCC Runtime",
            "  Library Exception 3.1; newlib's BSD-style licences).",
            f"  {GUEST_APPS_NOTICE} covers the programs built from the SheepStation-Apps",
            f"  repository. Source: {apps_lock['repository']}",
            f"  commit {apps_lock['commit']}",
            "",
        ]))
    return staged


def guest_tools_problems(app: Path) -> list[str]:
    """The packaged app must carry a shippable Guest Tools bundle and the program's notice."""
    contents = app / "Contents"
    shipped = contents / GUEST_TOOLS_DIR
    if not shipped.is_dir():
        return [f"no Guest Tools bundle at {GUEST_TOOLS_DIR} (#3757)"]
    # In the app the program's notice lives with the other notices, not beside the bundle.
    problems = guest_tools_bundle_problems(shipped, require_notice=False)
    notice_file = contents / GUEST_TOOLS_LICENCE_DIR / "NOTICE.txt"
    if not notice_file.is_file():
        problems.append(f"no Guest Tools program notice at {GUEST_TOOLS_LICENCE_DIR}/NOTICE.txt")
    else:
        notice_text = notice_file.read_text(errors="replace")
        for required in ("Isaac Braud", "SheepRazor", "GPL-2.0-or-later"):
            if required not in notice_text:
                problems.append(
                    f"{GUEST_TOOLS_LICENCE_DIR}/NOTICE.txt lacks {required!r} attribution"
                )
    apps_notice = contents / GUEST_TOOLS_LICENCE_DIR / GUEST_APPS_NOTICE
    text = apps_notice.read_text(errors="replace") if apps_notice.is_file() else ""
    if any(required not in text for required in GUEST_APPS_ATTRIBUTION):
        problems.append(f"no complete SheepStation-Apps notice at "
                        f"{GUEST_TOOLS_LICENCE_DIR}/{GUEST_APPS_NOTICE}")
    index = contents / LICENCE_DIR / LICENCE_INDEX
    if "guest-tools/" not in (index.read_text(errors="replace") if index.is_file() else ""):
        problems.append(f"{LICENCE_DIR}/{LICENCE_INDEX} has no entry for guest-tools/")
    return problems


# --- SheepStation OS 9.3 Beta 1 Upgrade Disc --------------------------------------------------

UPGRADE_DISC_DIR = "Resources/upgrade-disc"
UPGRADE_DISC_LICENCE_DIR = f"{LICENCE_DIR}/upgrade-disc"
DEFAULT_UPGRADE_DISC_BUNDLE = APP_ROOT / "build" / "upgrade-disc"
UPGRADE_DISC_NOTICE = "NOTICE.txt"
UPGRADE_DISC_PIN_SCHEMA = "sheepstation-upgrade-disc-pin/1"
UPGRADE_DISC_SCHEMA = "sheepstation-upgrade-disc/1"
UPGRADE_DISC_ID = "org.sheepstation.upgrade-disc"
UPGRADE_DISC_VERSION = "9.3.0-beta.1"
UPGRADE_TARGET_OS_VERSION = "9.3"
UPGRADE_MIN_OS_VERSION = "9.2.2"
UPGRADE_DISC_VOLUME_NAME = "SheepStation 9.3"
UPGRADE_VOLUME_NAME = UPGRADE_DISC_VOLUME_NAME
UPGRADE_IMAGE_FILENAME = "SheepStation-OS-9.3-Beta-1-Upgrade-Disc.dsk"
UPGRADE_OS_PACKAGE_ID = "org.sheepstation.os"
UPGRADE_BATCHIMAGE_PACKAGE_ID = "org.sheepstation.sheepbatchimage"
UPGRADE_BATCHIMAGE_VERSION = "1.0.0"
UPGRADE_BATCHIMAGE_APPS_REV = "74e1d2086edd34e6e11198faa9aed351c8725c3d"
UPGRADE_BATCHIMAGE_PEF_SHA256 = (
    "6d62fd93f1874f48a6202788b304273960203fe52c7b7ff9f6e7df54151da2f9"
)
UPGRADE_BATCHIMAGE_PEF_BYTES = 171793
UPGRADE_BATCHIMAGE_RESOURCE_SHA256 = (
    "fb42566898c00f61d6d623558935bf839076e7307f051251a755852298e3e955"
)
UPGRADE_BATCHIMAGE_RESOURCE_BYTES = 436
UPGRADE_GUEST_APPS_LOCK_COMMIT = "28b2c0f7859bbf61ebdd3d3bf3544fbb5f288eaa"
UPGRADE_MIN_GUEST_TOOLS_DISC_VERSION = 15
UPGRADE_DISC_SHIPPED = ("upgrade-disc.json", "upgrade-disc-pin.json")
UPGRADE_DISC_ATTRIBUTION = (
    "SheepStation-Apps",
    UPGRADE_BATCHIMAGE_APPS_REV,
    "libretrocrt",
    "libgcc",
    "newlib",
    "GCC Runtime Library Exception",
    "GPL-2.0-or-later",
)
UPGRADE_WALLPAPER_PURPLE_NAME = "SheepStation 9.3"
UPGRADE_WALLPAPER_CLASSIC_NAME = "SheepStation 9.3 Classic"
UPGRADE_ABOUT_OS93_NAME = "About SheepStation OS 9.3"
UPGRADE_ALLOWED_SYSTEM_FOLDER_INSTALL_PATHS = frozenset({
    "/system folder/startupscreen",
    f"/system folder/apple menu items/{UPGRADE_ABOUT_OS93_NAME.lower()}",
    f"/system folder/appearance/desktop pictures/{UPGRADE_WALLPAPER_PURPLE_NAME.lower()}",
    f"/system folder/appearance/desktop pictures/{UPGRADE_WALLPAPER_CLASSIC_NAME.lower()}",
})
UPGRADE_DISC_BUILDER = APP_ROOT / "tools" / "build-upgrade-disc.py"
_HEX64_RE = re.compile(r"^[0-9a-f]{64}$")


def _upgrade_disc_builder():
    spec = importlib.util.spec_from_file_location("build_upgrade_disc", UPGRADE_DISC_BUILDER)
    module = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    spec.loader.exec_module(module)
    return module


def upgrade_disc_bundle_problems(bundle: Path, require_notice: bool = True) -> list[str]:
    """Verify the OS 9.3 Beta 1 Upgrade Disc bundle against pinned Beta 1 invariants."""
    import hashlib
    import io
    import startup_screen_pict
    from core import apm
    from sheeplib import hfs

    problems: list[str] = []
    required_files = UPGRADE_DISC_SHIPPED + ((UPGRADE_DISC_NOTICE,) if require_notice else ())
    missing = [name for name in required_files if not (bundle / name).is_file()]
    if missing:
        return [
            f"Upgrade Disc bundle {bundle} lacks {', '.join(missing)} "
            "(run python3 SheepStation/tools/build-upgrade-disc.py)"
        ]

    if require_notice:
        notice_text = (bundle / UPGRADE_DISC_NOTICE).read_text(errors="replace")
        for needle in UPGRADE_DISC_ATTRIBUTION:
            if needle not in notice_text:
                problems.append(
                    f"Upgrade Disc {UPGRADE_DISC_NOTICE} lacks {needle!r} attribution"
                )

    try:
        pin = json.loads((bundle / "upgrade-disc-pin.json").read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        return problems + [f"Upgrade Disc pin is unreadable: {exc}"]
    if not isinstance(pin, dict):
        return problems + ["Upgrade Disc pin must be a JSON object"]
    expected_pin_keys = {
        "schema",
        "disc_id",
        "target_os_version",
        "verification",
        "catalog_sha256",
        "image_sha256",
        "image_filename",
    }
    if set(pin) != expected_pin_keys:
        problems.append(
            f"Upgrade Disc pin keys {sorted(pin)} != {sorted(expected_pin_keys)}"
        )
    if pin.get("schema") != UPGRADE_DISC_PIN_SCHEMA:
        problems.append(f"Upgrade Disc pin schema {pin.get('schema')!r} != {UPGRADE_DISC_PIN_SCHEMA!r}")
    if pin.get("disc_id") != UPGRADE_DISC_ID:
        problems.append(f"Upgrade Disc pin disc_id {pin.get('disc_id')!r} != {UPGRADE_DISC_ID!r}")
    if pin.get("target_os_version") != UPGRADE_TARGET_OS_VERSION:
        problems.append(
            f"Upgrade Disc pin target_os_version {pin.get('target_os_version')!r} != {UPGRADE_TARGET_OS_VERSION!r}"
        )
    if pin.get("verification") != "release-pinned-sha256":
        problems.append(
            f"Upgrade Disc pin verification {pin.get('verification')!r} != 'release-pinned-sha256'"
        )
    image_filename = str(pin.get("image_filename", ""))
    if image_filename != UPGRADE_IMAGE_FILENAME or "/" in image_filename:
        problems.append(
            f"Upgrade Disc pin image_filename {image_filename!r} != {UPGRADE_IMAGE_FILENAME!r}"
        )

    catalog_bytes = (bundle / "upgrade-disc.json").read_bytes()
    actual_catalog_sha = hashlib.sha256(catalog_bytes).hexdigest()
    pin_catalog_sha = pin.get("catalog_sha256")
    if not isinstance(pin_catalog_sha, str) or not _HEX64_RE.fullmatch(pin_catalog_sha):
        problems.append("Upgrade Disc pin catalog_sha256 must be 64 lowercase hex characters")
    elif pin_catalog_sha != actual_catalog_sha:
        problems.append(
            f"Upgrade Disc catalog_sha256 mismatch: pin={pin_catalog_sha}, actual={actual_catalog_sha}"
        )

    disc_path = bundle / UPGRADE_IMAGE_FILENAME
    if not disc_path.is_file():
        return problems + [f"Upgrade Disc image {UPGRADE_IMAGE_FILENAME} is missing"]
    disc_bytes = disc_path.read_bytes()
    actual_image_sha = hashlib.sha256(disc_bytes).hexdigest()
    pin_image_sha = pin.get("image_sha256")
    if not isinstance(pin_image_sha, str) or not _HEX64_RE.fullmatch(pin_image_sha):
        problems.append("Upgrade Disc pin image_sha256 must be 64 lowercase hex characters")
    elif pin_image_sha != actual_image_sha:
        problems.append(
            f"Upgrade Disc image_sha256 mismatch: pin={pin_image_sha}, actual={actual_image_sha}"
        )

    try:
        catalog = json.loads(catalog_bytes.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        return problems + [f"Upgrade Disc catalog is unreadable: {exc}"]
    if not isinstance(catalog, dict):
        return problems + ["Upgrade Disc catalog must be a JSON object"]

    expected_catalog_keys = {
        "schema",
        "disc_id",
        "disc_version",
        "target_os_version",
        "min_os_version",
        "requires_profile",
        "requires_host_caps",
        "media",
        "guest_tools",
        "packages",
    }
    if set(catalog) != expected_catalog_keys:
        problems.append(
            f"Upgrade Disc catalog keys {sorted(catalog)} != {sorted(expected_catalog_keys)}"
        )
    if catalog.get("schema") != UPGRADE_DISC_SCHEMA:
        problems.append(f"Upgrade Disc schema {catalog.get('schema')!r} != {UPGRADE_DISC_SCHEMA!r}")
    if catalog.get("disc_id") != UPGRADE_DISC_ID:
        problems.append(f"Upgrade Disc disc_id {catalog.get('disc_id')!r} != {UPGRADE_DISC_ID!r}")
    if catalog.get("disc_version") != UPGRADE_DISC_VERSION:
        problems.append(
            f"Upgrade Disc disc_version {catalog.get('disc_version')!r} != {UPGRADE_DISC_VERSION!r}"
        )
    if catalog.get("target_os_version") != UPGRADE_TARGET_OS_VERSION:
        problems.append(
            f"Upgrade Disc target_os_version {catalog.get('target_os_version')!r} != {UPGRADE_TARGET_OS_VERSION!r}"
        )
    if catalog.get("min_os_version") != UPGRADE_MIN_OS_VERSION:
        problems.append(
            f"Upgrade Disc min_os_version {catalog.get('min_os_version')!r} != {UPGRADE_MIN_OS_VERSION!r}"
        )
    if catalog.get("requires_profile") != "enhanced":
        problems.append(
            f"Upgrade Disc requires_profile {catalog.get('requires_profile')!r} != 'enhanced'"
        )
    if catalog.get("requires_host_caps") != []:
        problems.append(
            f"Upgrade Disc requires_host_caps {catalog.get('requires_host_caps')!r} must be []"
        )

    media = catalog.get("media")
    if not isinstance(media, dict) or set(media) != {"image_sha256", "image_size_bytes", "volume_name"}:
        problems.append("Upgrade Disc media descriptor is malformed")
    else:
        if media.get("image_sha256") != actual_image_sha:
            problems.append("Upgrade Disc catalog media.image_sha256 mismatches disc bytes")
        if media.get("image_size_bytes") != len(disc_bytes):
            problems.append("Upgrade Disc catalog media.image_size_bytes mismatches disc size")
        if media.get("volume_name") != UPGRADE_VOLUME_NAME:
            problems.append(
                f"Upgrade Disc media.volume_name {media.get('volume_name')!r} != {UPGRADE_VOLUME_NAME!r}"
            )

    try:
        gt_manifest_path = REPO_ROOT / "SheepShaver" / "tools" / "guest-tools" / "guest-tools.json"
        gt_lock_path = REPO_ROOT / "SheepShaver" / "tools" / "guest-tools" / "guest-apps.lock.json"
        expected_gt_version = json.loads(gt_manifest_path.read_text(encoding="utf-8"))["disc_version"]
        actual_lock_commit = json.loads(gt_lock_path.read_text(encoding="utf-8"))["commit"]
    except (OSError, KeyError, json.JSONDecodeError) as exc:
        return problems + [f"Cannot read Guest Tools checkout pins: {exc}"]

    if actual_lock_commit != UPGRADE_GUEST_APPS_LOCK_COMMIT:
        problems.append(
            f"guest-apps.lock.json commit {actual_lock_commit!r} != pinned {UPGRADE_GUEST_APPS_LOCK_COMMIT!r}"
        )
    if not isinstance(expected_gt_version, int) or expected_gt_version < UPGRADE_MIN_GUEST_TOOLS_DISC_VERSION:
        problems.append(
            f"guest-tools.json disc_version {expected_gt_version!r} must be >= {UPGRADE_MIN_GUEST_TOOLS_DISC_VERSION}"
        )

    gt_hook = catalog.get("guest_tools")
    if not isinstance(gt_hook, dict) or not set(gt_hook).issubset(
        {"disc_version", "disc_path", "guest_apps_lock_commit", "optional"}
    ):
        problems.append("Upgrade Disc guest_tools hook is missing or malformed")
    else:
        if gt_hook.get("disc_version") != expected_gt_version:
            problems.append(
                f"Upgrade Disc guest_tools.disc_version {gt_hook.get('disc_version')!r} "
                f"!= guest-tools.json {expected_gt_version!r}"
            )
        if gt_hook.get("guest_apps_lock_commit") != UPGRADE_GUEST_APPS_LOCK_COMMIT:
            problems.append(
                f"Upgrade Disc guest_tools.guest_apps_lock_commit "
                f"{gt_hook.get('guest_apps_lock_commit')!r} != {UPGRADE_GUEST_APPS_LOCK_COMMIT!r}"
            )
        if gt_hook.get("optional") is not True:
            problems.append("Upgrade Disc guest_tools.optional must be true")
        if gt_hook.get("disc_path") is not None:
            problems.append("Upgrade Disc guest_tools.disc_path must be null or omitted")

    packages = catalog.get("packages")
    if not isinstance(packages, list) or not packages:
        return problems + ["Upgrade Disc packages must be a non-empty list"]

    try:
        if len(disc_bytes) % apm.OPTICAL_SECTOR_BYTES != 0:
            problems.append(
                f"Upgrade Disc size {len(disc_bytes)} is not a multiple of {apm.OPTICAL_SECTOR_BYTES}"
            )
        _ddr, parts = apm.parse(disc_bytes)
        hfs_parts = [p for p in parts if p.type == "Apple_HFS"]
        if len(hfs_parts) != 1:
            return problems + [f"Upgrade Disc has {len(hfs_parts)} Apple_HFS partitions (expected 1)"]
        vol = hfs.HfsVolume(io.BytesIO(disc_bytes), base=hfs_parts[0].start * apm.BS)
        files, folders = vol.catalog_records()
        by_path = {vol.path_of(f): f for f in files}
    except Exception as exc:
        return problems + [f"Upgrade Disc is not a readable APM+HFS image: {exc}"]

    if vol.volname != UPGRADE_VOLUME_NAME:
        problems.append(f"Upgrade Disc HFS volume name {vol.volname!r} != {UPGRADE_VOLUME_NAME!r}")

    root_folders = [f for f in folders if f.parent == 1 and f.dirid == 2]
    if len(root_folders) != 1 or (root_folders[0].fd_flags & 0x0400) == 0:
        problems.append("Upgrade Disc root directory is missing kHasCustomIcon (0x0400)")

    icon_rec = by_path.get(("Icon\r",))
    if (
        icon_rec is None
        or icon_rec.ftype != b"icon"
        or icon_rec.creator != b"MACS"
        or (icon_rec.fd_flags & 0x4000) == 0
        or icon_rec.dlen != 0
        or icon_rec.rlen == 0
    ):
        problems.append("Upgrade Disc is missing invisible :Icon\\r custom volume icon")
    else:
        try:
            icon_rsrc = hfs.parse_resource_fork(vol.read_fork(icon_rec, resource=True))
            for rtype in ("ICN#", "icl4", "icl8", "ics#", "ics4", "ics8", "icns"):
                if (rtype, -16455) not in icon_rsrc or not icon_rsrc[(rtype, -16455)][1]:
                    problems.append(f"Upgrade Disc :Icon\\r missing resource ({rtype!r}, -16455)")
        except Exception as exc:
            problems.append(f"Upgrade Disc :Icon\\r resource fork invalid: {exc}")

    for rec in files:
        lname = rec.name.lower()
        if rec.ftype == b"shlb" or lname in ("opengllibrary", "system", "finder", "mac os rom"):
            problems.append(
                f"Upgrade Disc bundles forbidden file {':'.join(vol.path_of(rec))}"
            )

    try:
        bud = _upgrade_disc_builder()
        expected_ss_df, expected_ss_rf = startup_screen_pict.build_startup_screen_forks(
            REPO_ROOT / startup_screen_pict.DEFAULT_ASSET_REL
        )
        expected_ss_rf_sha = hashlib.sha256(expected_ss_rf).hexdigest()
        expected_purple_df = bud.encode_desktop_picture_jpeg(REPO_ROOT / bud.DEFAULT_PURPLE_TILE_REL)
        expected_classic_df = bud.encode_desktop_picture_jpeg(REPO_ROOT / bud.DEFAULT_CLASSIC_TILE_REL)
        expected_gt_ver = int(bud.load_guest_tools_hook()["disc_version"])
        expected_about_df = bud.build_about_os93_text(expected_gt_ver)
    except Exception as exc:
        return problems + [f"Cannot compute expected StartupScreen or wallpaper payloads: {exc}"]

    # A pre-staged bundle can bypass the MacBinary builder. Check the actual disc application.
    companion = by_path.get(("Install SheepStation OS 9.3",))
    try:
        if (companion is None or companion.ftype != b"APPL" or companion.creator != b"SS93"
                or companion.fd_flags != 0x0400 or companion.dlen < 12 or companion.rlen == 0
                or vol.read_fork(companion)[:12] != b"Joy!peffpwpc"):
            problems.append("Upgrade Disc requires /Install SheepStation OS 9.3 (APPL/SS93 PowerPC)")
        else:
            bud.require_installer_protocol(vol.read_fork(companion, resource=True))
    except (hfs.HfsError, bud.UpgradeDiscBuildError) as exc:
        problems.append(f"Upgrade Disc installer is incompatible: {exc}")

    by_pkg_id: dict[str, dict] = {}
    seen_installs: set[str] = set()
    for entry in packages:
        if not isinstance(entry, dict):
            problems.append("Upgrade Disc package entry must be an object")
            continue
        pkg_id = entry.get("package_id")
        if not isinstance(pkg_id, str) or not pkg_id or pkg_id in by_pkg_id:
            problems.append(f"Invalid or duplicate Upgrade Disc package_id {pkg_id!r}")
            continue
        by_pkg_id[pkg_id] = entry
        if entry.get("kind") not in ("os_upgrade", "app", "core_system", "guest_integration"):
            problems.append(f"Upgrade Disc package {pkg_id} has invalid kind {entry.get('kind')!r}")
        if entry.get("requires_profile") != "enhanced":
            problems.append(f"Upgrade Disc package {pkg_id} requires_profile must be 'enhanced'")
        if entry.get("requires_host_caps") != []:
            problems.append(f"Upgrade Disc package {pkg_id} requires_host_caps must be []")
        if entry.get("restart_mode") != "none":
            problems.append(f"Upgrade Disc package {pkg_id} restart_mode must be 'none'")

        payloads = entry.get("payloads")
        if not isinstance(payloads, list) or not payloads:
            problems.append(f"Upgrade Disc package {pkg_id} must declare payloads")
            continue
        for desc in payloads:
            if not isinstance(desc, dict):
                problems.append(f"Upgrade Disc package {pkg_id} has non-object payload")
                continue
            src = str(desc.get("source_path", ""))
            dst = str(desc.get("install_path", ""))
            if not src.startswith("/") or not dst.startswith("/"):
                problems.append(f"Upgrade Disc payload paths must start with '/': {src!r} -> {dst!r}")
                continue
            if dst.lower().startswith("/system folder/") and dst.lower() not in UPGRADE_ALLOWED_SYSTEM_FOLDER_INSTALL_PATHS:
                problems.append(f"Upgrade Disc payload targets forbidden System Folder path {dst!r}")
            if dst.lower() in seen_installs:
                problems.append(f"Duplicate Upgrade Disc install_path {dst!r}")
            seen_installs.add(dst.lower())
            fm = desc.get("finder_metadata")
            if not isinstance(fm, dict) or set(fm) != {"file_type", "creator", "fd_flags"}:
                problems.append(f"Upgrade Disc payload {src} has malformed finder_metadata")
                continue
            key = tuple(src[1:].split("/"))
            rec = by_path.get(key)
            if rec is None:
                problems.append(f"Upgrade Disc missing payload {src}")
                continue
            try:
                exp_code = (str(fm["file_type"]) + str(fm["creator"])).encode("mac_roman")
            except UnicodeEncodeError as exc:
                problems.append(f"Upgrade Disc payload {src} Finder metadata not MacRoman: {exc}")
                continue
            if (
                rec.ftype + rec.creator != exp_code
                or rec.fd_flags != fm["fd_flags"]
            ):
                problems.append(f"Upgrade Disc payload {src} Finder metadata mismatch on disc")
                continue
            df = vol.read_fork(rec)
            rf = vol.read_fork(rec, resource=True)
            if len(df) != desc.get("data_fork_bytes") or hashlib.sha256(df).hexdigest() != desc.get("data_fork_sha256"):
                problems.append(f"Upgrade Disc payload {src} data fork mismatch on disc")
            if len(rf) != desc.get("resource_fork_bytes") or hashlib.sha256(rf).hexdigest() != desc.get("resource_fork_sha256"):
                problems.append(f"Upgrade Disc payload {src} resource fork mismatch on disc")

    os_pkg = by_pkg_id.get(UPGRADE_OS_PACKAGE_ID)
    if os_pkg is None:
        problems.append(f"Upgrade Disc missing required package {UPGRADE_OS_PACKAGE_ID!r}")
    else:
        if os_pkg.get("kind") != "os_upgrade" or os_pkg.get("version") != UPGRADE_DISC_VERSION:
            problems.append(f"Upgrade Disc {UPGRADE_OS_PACKAGE_ID} version/kind mismatch")
        by_dst = {p.get("install_path"): p for p in os_pkg.get("payloads", []) if isinstance(p, dict)}
        ss = by_dst.get("/System Folder/StartupScreen")
        if ss is None:
            problems.append("Upgrade Disc os_upgrade missing /System Folder/StartupScreen")
        else:
            if (
                ss.get("data_fork_bytes") != len(expected_ss_df)
                or ss.get("data_fork_sha256") != hashlib.sha256(expected_ss_df).hexdigest()
                or ss.get("resource_fork_bytes") != len(expected_ss_rf)
                or ss.get("resource_fork_sha256") != expected_ss_rf_sha
                or ss.get("finder_metadata") != {"file_type": "PICT", "creator": "ttxt", "fd_flags": 0}
            ):
                problems.append("Upgrade Disc /System Folder/StartupScreen differs from deterministic C2 PICT")
        rm = by_dst.get("/Applications (Mac OS 9)/SheepStation OS 9.3 Beta 1 Read Me")
        if rm is None:
            problems.append("Upgrade Disc os_upgrade missing Read Me payload")
        else:
            rm_rec = by_path.get(tuple(str(rm.get("source_path", ""))[1:].split("/")))
            if rm_rec is not None:
                rm_text = vol.read_fork(rm_rec).decode("mac_roman", "replace")
                if "\n" in rm_text or "\u2014" in rm_text or "Apple" in rm_text:
                    problems.append("Upgrade Disc Read Me violates MacRoman CR / no-em-dash / zero-Apple-trademark rule")
        empty_sha = hashlib.sha256(b"").hexdigest()
        about_dst = f"/System Folder/Apple Menu Items/{UPGRADE_ABOUT_OS93_NAME}"
        about_src = f"/{UPGRADE_ABOUT_OS93_NAME}"
        about = by_dst.get(about_dst)
        if about is None:
            problems.append(f"Upgrade Disc os_upgrade missing {about_dst}")
        else:
            if (
                about.get("source_path") != about_src
                or about.get("data_fork_bytes") != len(expected_about_df)
                or about.get("data_fork_sha256") != hashlib.sha256(expected_about_df).hexdigest()
                or about.get("resource_fork_bytes") != 0
                or about.get("resource_fork_sha256") != empty_sha
                or about.get("finder_metadata") != {"file_type": "TEXT", "creator": "ttxt", "fd_flags": 0}
            ):
                problems.append(f"Upgrade Disc {about_dst} differs from deterministic About text")
            about_rec = by_path.get((UPGRADE_ABOUT_OS93_NAME,))
            if about_rec is not None:
                about_text = vol.read_fork(about_rec).decode("mac_roman", "replace")
                if "\n" in about_text or "\u2014" in about_text or "Apple" in about_text:
                    problems.append("Upgrade Disc About item violates MacRoman CR / no-em-dash / zero-Apple-trademark rule")
        for wp_name, expected_wp in (
            (UPGRADE_WALLPAPER_PURPLE_NAME, expected_purple_df),
            (UPGRADE_WALLPAPER_CLASSIC_NAME, expected_classic_df),
        ):
            wp_dst = f"/System Folder/Appearance/Desktop Pictures/{wp_name}"
            wp_src = f"/Desktop Pictures/{wp_name}"
            wp = by_dst.get(wp_dst)
            if wp is None:
                problems.append(f"Upgrade Disc os_upgrade missing {wp_dst}")
            else:
                if (
                    wp.get("source_path") != wp_src
                    or wp.get("data_fork_bytes") != len(expected_wp)
                    or wp.get("data_fork_sha256") != hashlib.sha256(expected_wp).hexdigest()
                    or wp.get("resource_fork_bytes") != 0
                    or wp.get("resource_fork_sha256") != empty_sha
                    or wp.get("finder_metadata") != {"file_type": "JPEG", "creator": "apcp", "fd_flags": 0}
                ):
                    problems.append(f"Upgrade Disc {wp_dst} differs from deterministic JPEG asset")
                wp_rec = by_path.get(("Desktop Pictures", wp_name))
                if wp_rec is not None and not vol.read_fork(wp_rec).startswith(b"\xff\xd8\xff\xe0"):
                    problems.append(f"Upgrade Disc {wp_src} lacks baseline JFIF header")

    sbi_pkg = by_pkg_id.get(UPGRADE_BATCHIMAGE_PACKAGE_ID)
    if sbi_pkg is None:
        problems.append(f"Upgrade Disc missing required package {UPGRADE_BATCHIMAGE_PACKAGE_ID!r}")
    else:
        if sbi_pkg.get("kind") != "app" or sbi_pkg.get("version") != UPGRADE_BATCHIMAGE_VERSION:
            problems.append(f"Upgrade Disc {UPGRADE_BATCHIMAGE_PACKAGE_ID} version/kind mismatch")
        sbi_payloads = sbi_pkg.get("payloads", [])
        if len(sbi_payloads) != 1:
            problems.append("Upgrade Disc SheepBatchImage must declare exactly 1 payload")
        else:
            p0 = sbi_payloads[0]
            if (
                p0.get("install_path") != "/Applications (Mac OS 9)/SheepBatchImage"
                or p0.get("data_fork_bytes") != UPGRADE_BATCHIMAGE_PEF_BYTES
                or p0.get("data_fork_sha256") != UPGRADE_BATCHIMAGE_PEF_SHA256
                or p0.get("resource_fork_bytes") != UPGRADE_BATCHIMAGE_RESOURCE_BYTES
                or p0.get("resource_fork_sha256") != UPGRADE_BATCHIMAGE_RESOURCE_SHA256
                or p0.get("finder_metadata") != {"file_type": "APPL", "creator": "SbI1", "fd_flags": 0}
            ):
                problems.append("Upgrade Disc SheepBatchImage payload does not match pinned Beta 1 hashes")

    return problems


def stage_upgrade_disc(bundle: Path, stage_dir: Path) -> dict[str, Path]:
    """Stage the OS 9.3 Beta 1 Upgrade Disc and its notice for the tauri overlay.

    Call AFTER `stage_licences` (it writes the index this appends to).
    """
    problems = upgrade_disc_bundle_problems(bundle, require_notice=True)
    if problems:
        raise PackagingError("Upgrade Disc: " + "; ".join(problems))
    index = stage_dir / "Licenses" / LICENCE_INDEX
    if not index.is_file():
        raise PackagingError(f"stage_licences must run first: no {index}")
    target = stage_dir / "upgrade-disc"
    if target.exists():
        shutil.rmtree(target)
    target.mkdir(parents=True)
    staged: dict[str, Path] = {}
    for name in (*UPGRADE_DISC_SHIPPED, UPGRADE_IMAGE_FILENAME):
        shutil.copyfile(bundle / name, target / name)
        (target / name).chmod(0o644)
        staged[f"{UPGRADE_DISC_DIR}/{name}"] = target / name
    notice_dir = stage_dir / "Licenses" / "upgrade-disc"
    notice_dir.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(bundle / UPGRADE_DISC_NOTICE, notice_dir / "NOTICE.txt")
    (notice_dir / "NOTICE.txt").chmod(0o644)
    staged[f"{UPGRADE_DISC_LICENCE_DIR}/NOTICE.txt"] = notice_dir / "NOTICE.txt"
    with index.open("a") as handle:
        handle.write("\n".join([
            "SheepStation OS 9.3 Beta 1 Upgrade Disc",
            "---------------------------------------",
            "upgrade-disc/",
            f"  Provides: Contents/{UPGRADE_DISC_DIR}",
            "  Bundles the Install SheepStation OS 9.3 companion, StartupScreen, Read Me,",
            "  and the SheepBatchImage",
            "  PowerPC application built from SheepStation-Apps (GPL-2.0-or-later; zero Apple",
            "  binaries are bundled). NOTICE.txt names the SheepStation-Apps commit, the",
            "  #![no_std] sheep-batch-filter staticlib, and the Retro68, libgcc, and newlib",
            "  runtime pieces (GPL-3.0-or-later with GCC Runtime Library Exception 3.1; newlib's",
            "  BSD-style licences).",
            "  Source: https://github.com/khawkins98/SheepStation-Apps",
            f"  commit {UPGRADE_BATCHIMAGE_APPS_REV}",
            "",
        ]))
    return staged


def upgrade_disc_problems(app: Path) -> list[str]:
    """The packaged app must carry a verified OS 9.3 Beta 1 Upgrade Disc and notice."""
    contents = app / "Contents"
    shipped = contents / UPGRADE_DISC_DIR
    if not shipped.is_dir():
        return [f"no Upgrade Disc bundle at {UPGRADE_DISC_DIR}"]
    problems = upgrade_disc_bundle_problems(shipped, require_notice=False)
    notice_file = contents / UPGRADE_DISC_LICENCE_DIR / "NOTICE.txt"
    if not notice_file.is_file():
        problems.append(f"no Upgrade Disc notice at {UPGRADE_DISC_LICENCE_DIR}/NOTICE.txt")
    else:
        notice_text = notice_file.read_text(errors="replace")
        for needle in UPGRADE_DISC_ATTRIBUTION:
            if needle not in notice_text:
                problems.append(
                    f"{UPGRADE_DISC_LICENCE_DIR}/NOTICE.txt lacks {needle!r} attribution"
                )
    index = contents / LICENCE_DIR / LICENCE_INDEX
    if not index.is_file():
        problems.append(f"{LICENCE_DIR}/{LICENCE_INDEX} has no entry for upgrade-disc/")
    else:
        sections = _parse_readme_sections(index.read_text(errors="replace"))
        upgrade_sections = [body for name, body in sections if name == "upgrade-disc"]
        if len(upgrade_sections) != 1:
            problems.append(
                f"{LICENCE_DIR}/{LICENCE_INDEX} must declare exactly one upgrade-disc/ section"
            )
        else:
            provides: list[str] = []
            spdx_values: list[str] = []
            for raw in upgrade_sections[0]:
                stripped = raw.strip()
                if stripped.startswith("Provides:"):
                    provides.extend(
                        item.strip()
                        for item in stripped.split(":", 1)[1].split(",")
                        if item.strip()
                    )
                match = SPDX_LINE_RE.match(raw)
                if match:
                    spdx_values.append(match.group(1).strip())
            if provides != [f"Contents/{UPGRADE_DISC_DIR}"] or spdx_values:
                problems.append(
                    f"{LICENCE_DIR}/{LICENCE_INDEX} upgrade-disc/ must declare exact "
                    f"Provides: Contents/{UPGRADE_DISC_DIR} with no SPDX line"
                )
    return problems


def helper_bundle_problems(app: Path) -> list[str]:
    """Verify Option B helper bundle layout and Info.plist policy."""
    contents = app / "Contents"
    helper_app = contents / HELPER_BUNDLE_REL
    if not helper_app.is_dir():
        return [f"no helper app bundle at Contents/{HELPER_BUNDLE_REL}"]
    problems: list[str] = []
    binary = contents / HELPER_BINARY_REL
    if not binary.is_file() or not os.access(binary, os.X_OK):
        problems.append(f"no executable helper engine at Contents/{HELPER_BINARY_REL}")
    icon = contents / HELPER_RESOURCES_REL / "icon.icns"
    if not icon.is_file():
        problems.append(f"no helper icon at Contents/{HELPER_RESOURCES_REL}/icon.icns")
    plist_path = contents / HELPER_PLIST_REL
    if not plist_path.is_file():
        problems.append(f"no helper Info.plist at Contents/{HELPER_PLIST_REL}")
        return problems
    try:
        with plist_path.open("rb") as handle:
            plist = plistlib.load(handle)
    except (OSError, ValueError, TypeError, plistlib.InvalidFileException) as exc:
        return problems + [f"cannot read helper Info.plist: {exc}"]
    if plist.get("LSMinimumSystemVersion") != RELEASE_MACOS_TARGET:
        problems.append(
            f"helper LSMinimumSystemVersion must be {RELEASE_MACOS_TARGET}, got {plist.get('LSMinimumSystemVersion')!r}"
        )
    if plist.get("CFBundleIdentifier") != HELPER_BUNDLE_ID:
        problems.append(
            f"helper CFBundleIdentifier must be {HELPER_BUNDLE_ID!r}, got {plist.get('CFBundleIdentifier')!r}"
        )
    if plist.get("CFBundleExecutable") != BINARY_NAME:
        problems.append(
            f"helper CFBundleExecutable must be {BINARY_NAME!r}, got {plist.get('CFBundleExecutable')!r}"
        )
    if bool(plist.get("LSUIElement", False)):
        problems.append(f"helper LSUIElement must be false or absent for Option B, got {plist.get('LSUIElement')!r}")
    if "CFBundleDocumentTypes" in plist:
        problems.append("helper Info.plist must not declare CFBundleDocumentTypes")
    for usage_key in ("NSMicrophoneUsageDescription", "NSCameraUsageDescription"):
        val = plist.get(usage_key)
        if not isinstance(val, str) or not val.strip():
            problems.append(f"helper Info.plist must declare non-empty {usage_key}")
    helper_macos = contents / HELPER_CONTENTS_REL / "MacOS"
    if helper_macos.is_dir():
        for entry in sorted(helper_macos.iterdir()):
            if entry.is_symlink() or entry.is_dir() or not is_macho(entry):
                problems.append(
                    f"non-Mach-O entry {entry.relative_to(app)} must not live in helper Contents/MacOS/ "
                    f"(Apple codesign rejects data files there; stage under Contents/{HELPER_RESOURCES_REL}/)"
                )
    for spec in HOST_SERVICE_HELPERS:
        if (contents / spec.bundle_rel).is_file():
            for sibling_name in spec.required_sibling_files:
                resource_rel = f"{HELPER_RESOURCES_REL}/{sibling_name}"
                if not (contents / resource_rel).is_file():
                    problems.append(
                        f"missing required file Contents/{resource_rel} alongside Contents/{spec.bundle_rel}"
                    )
    return problems


def _read_entitlements(path: Path, runner: Callable[..., subprocess.CompletedProcess] = subprocess.run) -> tuple[dict, str | None]:
    proc = runner(["codesign", "-d", "--entitlements", ":-", str(path)], capture_output=True, text=True)
    if proc.returncode != 0:
        detail = (proc.stderr or proc.stdout).strip()
        return {}, f"codesign -d --entitlements failed on {path}: {detail or f'exit {proc.returncode}'}"
    raw = (proc.stdout or "").strip()
    if not raw:
        return {}, None
    try:
        parsed = plistlib.loads(raw.encode("utf-8"))
        return (parsed if isinstance(parsed, dict) else {}), None
    except (ValueError, TypeError, plistlib.InvalidFileException) as exc:
        return {}, f"cannot parse entitlements on {path}: {exc}"


def media_usage_problems(app: Path) -> list[str]:
    """Verify outer Info.plist declares microphone and camera TCC usage descriptions."""
    plist_path = app / "Contents" / "Info.plist"
    if not plist_path.is_file():
        return ["no outer Info.plist at Contents/Info.plist"]
    try:
        with plist_path.open("rb") as handle:
            plist = plistlib.load(handle)
    except (OSError, ValueError, TypeError, plistlib.InvalidFileException) as exc:
        return [f"cannot read outer Info.plist: {exc}"]
    problems: list[str] = []
    for usage_key in ("NSMicrophoneUsageDescription", "NSCameraUsageDescription"):
        val = plist.get(usage_key)
        if not isinstance(val, str) or not val.strip():
            problems.append(f"outer Info.plist must declare non-empty {usage_key}")
    return problems


def entitlement_problems(app: Path, runner: Callable[..., subprocess.CompletedProcess] = subprocess.run) -> list[str]:
    """Helper carries JIT + media entitlements; outer carries media without JIT; unar carries none."""
    contents = app / "Contents"
    helper_app = contents / HELPER_BUNDLE_REL
    helper_binary = contents / HELPER_BINARY_REL
    problems: list[str] = []
    for target in (helper_binary, helper_app):
        if not target.exists():
            continue
        ents, err = _read_entitlements(target, runner=runner)
        if err:
            problems.append(err)
        else:
            for req_key in (JIT_ENTITLEMENT_KEY, *MEDIA_ENTITLEMENT_KEYS):
                if not bool(ents.get(req_key, False)):
                    problems.append(f"{target.relative_to(app)} lacks {req_key}")
            if bool(ents.get(DISALLOWED_JIT_ENTITLEMENT_KEY, False)):
                problems.append(f"{target.relative_to(app)} must not carry {DISALLOWED_JIT_ENTITLEMENT_KEY}")
            if bool(ents.get(HYPERVISOR_ENTITLEMENT_KEY, False)):
                problems.append(f"{target.relative_to(app)} must not carry {HYPERVISOR_ENTITLEMENT_KEY}")
    outer_targets: list[Path] = [app]
    outer_bin = contents / "MacOS" / "SheepStation"
    if outer_bin.exists():
        outer_targets.append(outer_bin)
    for target in outer_targets:
        ents, err = _read_entitlements(target, runner=runner)
        if err:
            problems.append(err)
        else:
            label = target.name if target == app else str(target.relative_to(app))
            if bool(ents.get(JIT_ENTITLEMENT_KEY, False)):
                problems.append(f"{label} must not carry {JIT_ENTITLEMENT_KEY}")
            if bool(ents.get(DISALLOWED_JIT_ENTITLEMENT_KEY, False)):
                problems.append(f"{label} must not carry {DISALLOWED_JIT_ENTITLEMENT_KEY}")
            if bool(ents.get(HYPERVISOR_ENTITLEMENT_KEY, False)):
                problems.append(f"{label} must not carry {HYPERVISOR_ENTITLEMENT_KEY}")
            for req_key in MEDIA_ENTITLEMENT_KEYS:
                if not bool(ents.get(req_key, False)):
                    problems.append(f"{label} lacks {req_key}")
    aux_targets: list[Path] = []
    unar_bin = contents / "MacOS" / UNAR_NAME
    if unar_bin.exists():
        aux_targets.append(unar_bin)
    mcp_bridge_bin = contents / "MacOS" / MCP_BRIDGE_NAME
    if mcp_bridge_bin.exists():
        aux_targets.append(mcp_bridge_bin)
    for target in aux_targets:
        ents, err = _read_entitlements(target, runner=runner)
        if err:
            problems.append(err)
        else:
            label = str(target.relative_to(app))
            for forbidden in (
                JIT_ENTITLEMENT_KEY,
                DISALLOWED_JIT_ENTITLEMENT_KEY,
                HYPERVISOR_ENTITLEMENT_KEY,
                *MEDIA_ENTITLEMENT_KEYS,
            ):
                if bool(ents.get(forbidden, False)):
                    problems.append(f"{label} must not carry {forbidden}")
    for spec in HOST_SERVICE_HELPERS:
        helper_target = contents / spec.bundle_rel
        if not helper_target.exists():
            continue
        ents, err = _read_entitlements(helper_target, runner=runner)
        if err:
            problems.append(err)
            continue
        label = str(helper_target.relative_to(app))
        for required in spec.required_entitlements:
            if not bool(ents.get(required, False)):
                problems.append(f"{label} lacks {required}")
        for forbidden in spec.forbidden_entitlements:
            if bool(ents.get(forbidden, False)):
                problems.append(f"{label} must not carry {forbidden}")
    return problems


def sign_app_bottom_up(app: Path, identity: str = "-",
                       entitlements: Path = HELPER_ENTITLEMENTS,
                       outer_entitlements: Path = OUTER_ENTITLEMENTS,
                       host_service_entitlements: dict[str, Path] | None = None,
                       runner: Callable[[list[str]], str] = run) -> None:
    """Notarization-safe bottom-up signing: JIT+media on helper, media-only on outer."""
    if not entitlements.is_file():
        raise PackagingError(f"helper entitlements file missing: {entitlements}")
    if not outer_entitlements.is_file():
        raise PackagingError(f"outer entitlements file missing: {outer_entitlements}")
    contents = app / "Contents"
    base_flags = ["--force", "--sign", identity]
    if identity != "-":
        base_flags += ["--options", "runtime", "--timestamp"]
    else:
        base_flags += ["--timestamp=none"]

    def sign(target: Path, entitlements_path: Path | None = None) -> None:
        argv = ["codesign", *base_flags]
        if entitlements_path is not None:
            argv += ["--entitlements", str(entitlements_path)]
        argv.append(str(target))
        runner(argv)

    # 1. Outer Frameworks/*.dylib, Contents/MacOS/unar, and Contents/MacOS/mcp-stdio-bridge (no JIT entitlement).
    outer_fw = contents / "Frameworks"
    if outer_fw.is_dir():
        for dylib in sorted(outer_fw.glob("*.dylib")):
            sign(dylib)
    unar = contents / "MacOS" / UNAR_NAME
    if unar.is_file():
        sign(unar)
    mcp_bridge = contents / "MacOS" / MCP_BRIDGE_NAME
    if mcp_bridge.is_file():
        sign(mcp_bridge)

    # 3. Helper Contents/Frameworks/*.dylib (no JIT entitlement).
    helper_fw = contents / HELPER_FRAMEWORKS_REL
    if helper_fw.is_dir():
        for dylib in sorted(helper_fw.glob("*.dylib")):
            sign(dylib)

    # 3b. Optional sibling host-service helper executables inside Helper.app/Contents/MacOS/.
    ent_overrides = host_service_entitlements or {}
    for spec in HOST_SERVICE_HELPERS:
        helper_target = contents / spec.bundle_rel
        if not helper_target.is_file():
            continue
        helper_ents = ent_overrides.get(spec.bundle_rel, spec.entitlements)
        if not helper_ents.is_file():
            raise PackagingError(f"{spec.verify_label} entitlements file missing: {helper_ents}")
        sign(helper_target, helper_ents)

    # 4. Helper Mach-O binary WITH JIT + media entitlements.
    helper_bin = contents / HELPER_BINARY_REL
    if not helper_bin.is_file():
        raise PackagingError(f"helper binary missing for signing: {helper_bin}")
    sign(helper_bin, entitlements)

    # 5. Helper .app bundle WITH JIT + media entitlements.
    helper_app = contents / HELPER_BUNDLE_REL
    sign(helper_app, entitlements)

    # 6. Outer SheepStation.app WITH media-only entitlements (no JIT or hypervisor).
    sign(app, outer_entitlements)


DISK_IMAGE_ASSOCIATION_EXTS = ("dsk", "img", "hfv", "iso", "toast", "cdr", "dmg")


def document_type_problems(app: Path) -> list[str]:
    """Verify outer Info.plist declares .sheepstation, .sheepvm (package), and disk images."""
    plist_path = app / "Contents" / "Info.plist"
    if not plist_path.is_file():
        return ["no outer Info.plist at Contents/Info.plist"]
    try:
        with plist_path.open("rb") as handle:
            plist = plistlib.load(handle)
    except (OSError, ValueError, TypeError, plistlib.InvalidFileException) as exc:
        return [f"cannot read outer Info.plist: {exc}"]

    doc_types = plist.get("CFBundleDocumentTypes")
    if not isinstance(doc_types, list) or not doc_types:
        return ["outer Info.plist must declare CFBundleDocumentTypes"]

    by_ext: dict[str, dict] = {}
    for entry in doc_types:
        if not isinstance(entry, dict):
            continue
        for ext in entry.get("CFBundleTypeExtensions", []) or []:
            if isinstance(ext, str):
                by_ext[ext.lower()] = entry

    problems: list[str] = []
    sheepstation_doc = by_ext.get("sheepstation")
    if sheepstation_doc is None:
        problems.append("outer Info.plist must declare .sheepstation in CFBundleDocumentTypes")
    else:
        if sheepstation_doc.get("LSHandlerRank") != "Owner":
            problems.append(
                f".sheepstation must declare LSHandlerRank 'Owner', got {sheepstation_doc.get('LSHandlerRank')!r}"
            )
        if sheepstation_doc.get("CFBundleTypeRole") not in ("Editor", "Viewer"):
            problems.append(
                f".sheepstation must declare Editor/Viewer CFBundleTypeRole, got {sheepstation_doc.get('CFBundleTypeRole')!r}"
            )

    sheepvm_doc = by_ext.get("sheepvm")
    if sheepvm_doc is None:
        problems.append("outer Info.plist must declare .sheepvm in CFBundleDocumentTypes")
    else:
        if sheepvm_doc.get("LSTypeIsPackage") is not True:
            problems.append("outer Info.plist .sheepvm must declare LSTypeIsPackage=true")
        if sheepvm_doc.get("CFBundleTypeRole") not in ("Editor", "Viewer"):
            problems.append(
                f".sheepvm must declare Editor/Viewer CFBundleTypeRole, got {sheepvm_doc.get('CFBundleTypeRole')!r}"
            )
        if sheepvm_doc.get("LSHandlerRank") not in ("Default", "Alternate"):
            problems.append(
                f".sheepvm must declare Default or Alternate LSHandlerRank, got {sheepvm_doc.get('LSHandlerRank')!r}"
            )

    for ext in DISK_IMAGE_ASSOCIATION_EXTS:
        disk_doc = by_ext.get(ext)
        if disk_doc is None:
            problems.append(f"outer Info.plist must declare .{ext} in CFBundleDocumentTypes")
        elif disk_doc.get("LSHandlerRank") != "Alternate":
            problems.append(
                f".{ext} must declare LSHandlerRank 'Alternate', got {disk_doc.get('LSHandlerRank')!r}"
            )
    return problems


def retired_launcher_problems(app: Path) -> list[str]:
    """Verify the bundle carries zero CPython runtime, zero wrapper scripts, and native resources (#98 1A/1B)."""
    contents = app / "Contents"
    resources = contents / "Resources"
    problems: list[str] = []
    if (resources / "python").exists():
        problems.append("retired bundled CPython present at Contents/Resources/python (#98 1B)")
    if (resources / "launcher").exists():
        problems.append("retired launcher tree present at Contents/Resources/launcher (#98 1A)")
    if resources.is_dir():
        retired_names = {"sheep", "ss-slot-boot.sh", "ss-reap.sh", "apm-tool", "boot-signature.sh"}
        for entry in sorted(resources.rglob("*")):
            if entry.is_file() or entry.is_symlink():
                if entry.suffix == ".py" or entry.name in retired_names:
                    problems.append(
                        f"retired launcher script bundled at {entry.relative_to(app)} (#98 1A/1B)"
                    )
    pef = resources / "ether-ndrv" / "ethernet-pci.pef"
    if not pef.is_file():
        problems.append("missing ethernet-pci.pef at Contents/Resources/ether-ndrv/ethernet-pci.pef")
    faq = resources / "docs" / "FAQ.md"
    if not faq.is_file():
        problems.append("missing FAQ.md at Contents/Resources/docs/FAQ.md")
    return problems


def verify_app(app: Path) -> list[str]:
    """Problems that would stop the bundled engine from running away from this checkout."""
    contents = app / "Contents"
    helper_app = contents / HELPER_BUNDLE_REL
    binary = contents / HELPER_BINARY_REL
    if not binary.is_file() or not os.access(binary, os.X_OK):
        return [f"no executable engine at {binary}"]
    problems = helper_bundle_problems(app)
    problems += document_type_problems(app)
    problems += media_usage_problems(app)
    problems += bundle_macho_problems(app)
    if not has_engine_marker(binary):
        problems.append(f"{binary.relative_to(app)} lacks the NewSheep engine marker")
    problems += retired_launcher_problems(app)
    problems += deployment_problems(app)
    problems += licence_problems(app)
    problems += sheepssl_problems(app)
    problems += gplv2_licence_problems(app)
    problems += app_dependency_problems(app)
    problems += unar_problems(app)
    problems += mcp_packaging_problems(app)
    problems += guest_tools_problems(app)
    problems += upgrade_disc_problems(app)
    problems += entitlement_problems(app)
    verify_targets = [
        ("unar", ["codesign", "--verify", "--strict", str(contents / "MacOS" / UNAR_NAME)]),
        ("helper", ["codesign", "--verify", "--strict", str(helper_app)]),
        ("outer", ["codesign", "--verify", "--deep", "--strict", str(app)]),
    ]
    mcp_bridge = contents / "MacOS" / MCP_BRIDGE_NAME
    if mcp_bridge.is_file():
        verify_targets.append(("mcp-bridge", ["codesign", "--verify", "--strict", str(mcp_bridge)]))
    for spec in HOST_SERVICE_HELPERS:
        helper_target = contents / spec.bundle_rel
        if helper_target.is_file():
            verify_targets.append((spec.verify_label, ["codesign", "--verify", "--strict", str(helper_target)]))
    for label, args in verify_targets:
        proc = subprocess.run(args, capture_output=True, text=True)
        if proc.returncode != 0:
            problems.append(f"codesign --verify ({label}) failed: {proc.stderr.strip()}")
    return problems


MACHO_MAGICS = {b"\xcf\xfa\xed\xfe", b"\xce\xfa\xed\xfe", b"\xca\xfe\xba\xbe", b"\xbe\xba\xfe\xca", b"\xfe\xed\xfa\xcf", b"\xfe\xed\xfa\xce",
                b"\xca\xfe\xba\xbf", b"\xbf\xba\xfe\xca"}


def sha256_of(path: Path) -> str:
    import hashlib
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def extract_tar(archive: Path, dest: Path, members: list[str] | None = None) -> None:
    """Unpack with the system bsdtar (it reads .tar.zst, which Python's tarfile does not before
    3.14). The archive's sha256 was already checked, so its contents are the pinned build's."""
    dest.mkdir(parents=True, exist_ok=True)
    run(["tar", "-xf", str(archive), "-C", str(dest)] + (members or []))


def is_macho(path: Path) -> bool:
    if path.is_symlink() or not path.is_file():
        return False
    with path.open("rb") as handle:
        return handle.read(4) in MACHO_MAGICS


# --- SheepStation's own Rust crates and npm packages (#2549) ----------------------------------
#
# WHY. The SheepStation executable is ~250 Rust crates (tauri, serde, objc2...) compiled into one
# Mach-O, and its frontend is a vite bundle that inlines npm packages (html2canvas, the
# tauri JS API). Almost all of those licences (MIT, Apache-2.0, BSD, MPL-2.0) require their text
# to travel with a binary distribution; #2547 covered only the dylibs and #2550 the Python.
#
# WHAT SHIPS, AND HOW EACH SET IS FOUND (never a hand-kept list):
#   * Rust: `cargo metadata --locked --filter-platform aarch64-apple-darwin` on src-tauri, then the
#     closure of NORMAL dependency edges from the app crate. Build-dependencies (tauri-build and
#     what it pulls in) only run on the build host and are excluded; dev-dependencies too.
#     Proc-macro crates are reached through normal edges and are included (over-inclusion is
#     harmless; their expansion is in the binary). Default features only, as `tauri build` uses:
#     the `ui-test` feature's wdio crates are not in a release app.
#   * npm: the module ids the real release `vite build` rolled into its output chunks (recorded by
#     the plugin in vite.config.ts when SILICONSHEEP_BUNDLED_MODULES is set), mapped to their
#     packages, PLUS each bundled package's production dependency closure from `pnpm list --prod`,
#     because some packages ship pre-bundled code that inlines their dependencies (html2canvas
#     carries css-line-break, text-segmentation, utrie and base64-arraybuffer, none of which appear
#     as separate modules). devDependencies are excluded unless their code is in the bundle: vite's
#     and rolldown's small runtime helpers are, so they get notices too.
#
# Licence texts come from each package's own published files (cargo registry source / node_modules),
# LICENSE*/COPYING*/NOTICE* at its root and up to two directories down (packages may keep their
# licence texts in docs/ and vendor/*/ subdirectories). A package that publishes no licence text
# stops packaging, unless licences/overrides.json names it with the licence it declares; then the
# standard SPDX text from licences/texts/ ships with a note saying so. A changed declared licence
# also stops packaging.
#
# NOT ESTABLISHED: that a package's files cover every component of an AND expression, or every file
# inside it (we copy what upstream publishes, as for the dylibs); that the chosen alternative of an
# OR licence is recorded anywhere but the override notes; anything about the Apple-SDK-derived
# objc2 bindings beyond their declared licence.

APP_LICENCE_DATA = APP_ROOT / "licences"
CARGO_TARGET = "aarch64-apple-darwin"
DEP_MANIFEST = "third-party.json"
RUST_DIR = "rust"
NPM_DIR = "npm"
BUNDLED_MODULES_ENV = "SILICONSHEEP_BUNDLED_MODULES"
# Virtual modules the bundler injects into the output chunks, and the package chain that resolves
# their owner (rolldown is vite's dependency, not a direct one of ours).
BUNDLER_RUNTIME = {"vite/": ("vite",), "rolldown/": ("vite", "rolldown")}
DEP_LICENCE_NAME = re.compile(r"^(un)?(licen[cs]e|copying|copyright|notice|authors)([._-].*)?$",
                              re.IGNORECASE)
# `license.rs`, `LICENSE.json` and friends are code or metadata, not licence texts.
NOT_TEXT_SUFFIXES = {".rs", ".js", ".mjs", ".cjs", ".ts", ".json", ".map", ".py", ".toml", ".css"}
SKIP_DIRS = {"node_modules", ".git", "test", "tests", "benches", "examples", "fixtures"}
LICENCE_SEARCH_DEPTH = 2
# A crate's source path as rustc embeds it in panic locations of a release binary.
CRATE_SOURCE_PATH = re.compile(
    rb"/registry/src/[^/\x00]+/([A-Za-z0-9_-]+?)-(\d+\.\d+\.\d+[A-Za-z0-9.+-]*)/")
COPYLEFT = re.compile(r"\b(A?GPL|LGPL|MPL|EPL|CDDL|EUPL|OSL|CC-BY-SA)", re.IGNORECASE)
SPDX_PLACEHOLDER = re.compile(r"<year>\s*<[^>]+>")


@dataclass
class AppDependency:
    kind: str  # "cargo" or "npm"
    name: str
    version: str
    declared: str | None
    root: Path
    files: list[str] = field(default_factory=list)  # relative to root
    authors: list[str] = field(default_factory=list)
    repository: str | None = None
    override: dict | None = None

    @property
    def key(self) -> tuple[str, str]:
        return (self.name, self.version)

    @property
    def bundle_dir(self) -> str:
        top = RUST_DIR if self.kind == "cargo" else NPM_DIR
        return f"{top}/{self.name.replace('/', '+')}-{self.version}"


def package_licence_files(root: Path, declared_file: str | None = None) -> list[str]:
    """Licence-like files a published package carries, as paths relative to its root."""
    found: set[str] = set()
    for dirpath, dirnames, filenames in os.walk(root):
        rel = Path(dirpath).relative_to(root)
        dirnames[:] = sorted(d for d in dirnames
                             if d not in SKIP_DIRS and len(rel.parts) < LICENCE_SEARCH_DEPTH)
        for name in filenames:
            if DEP_LICENCE_NAME.match(name) and Path(name).suffix.lower() not in NOT_TEXT_SUFFIXES:
                found.add((rel / name).as_posix())
    if declared_file and (root / declared_file).is_file():
        found.add(Path(declared_file).as_posix())
    return sorted(found)


def is_licence_text(path: Path) -> bool:
    """A file that can stand as the licence notice: not empty, not an AUTHORS list, and not an
    SPDX tag-value document (the tauri npm plugins ship only LICENSE.spdx, which names the
    licence but does not contain it)."""
    if path.name.lower().startswith("authors") or not path.is_file():
        return False
    head = path.read_bytes()[:4096].lstrip()
    return bool(head) and not head.startswith(b"SPDXVersion:")


def cargo_metadata(runner: Callable[..., str] = run, offline: bool = False) -> dict:
    argv = ["cargo", "metadata", "--format-version", "1", "--locked",
            "--filter-platform", CARGO_TARGET, "--manifest-path", str(TAURI_DIR / "Cargo.toml")]
    if offline:
        argv.append("--offline")
    return json.loads(runner(argv))


def shipped_crates(metadata: dict) -> list[AppDependency]:
    """The crates linked into the app: normal-edge closure from the resolve root."""
    packages = {p["id"]: p for p in metadata["packages"]}
    nodes = {n["id"]: n for n in metadata["resolve"]["nodes"]}
    root = metadata["resolve"]["root"]
    if root is None:
        raise PackagingError("cargo metadata has no resolve root (expected the silicon-sheep crate)")
    seen: set[str] = set()
    queue = [root]
    while queue:
        current = queue.pop()
        if current in seen:
            continue
        seen.add(current)
        for dep in nodes[current]["deps"]:
            # kind null = [dependencies]; "build"/"dev" never reach the shipped binary.
            if any(kind.get("kind") is None for kind in dep["dep_kinds"]):
                queue.append(dep["pkg"])
    seen.discard(root)
    crates = []
    for package_id in sorted(seen):
        package = packages[package_id]
        if package.get("source") is None:
            # Normal edges have already been traversed. Only the exact first-party
            # workspace member shares the app's licence and needs no vendor notice.
            if (package["name"] == "sheepstation-core"
                    and package_id in metadata.get("workspace_members", [])
                    and Path(package["manifest_path"]).resolve() == (APP_ROOT / "core/Cargo.toml").resolve()):
                continue
            raise PackagingError(f"crate {package['name']} is a path dependency; licence notices "
                                 "only know registry crates (extend #2549's step first)")
        crate_root = Path(package["manifest_path"]).parent
        crates.append(AppDependency(
            kind="cargo", name=package["name"], version=package["version"],
            declared=package.get("license"), root=crate_root,
            files=package_licence_files(crate_root, package.get("license_file")),
            authors=list(package.get("authors") or []), repository=package.get("repository")))
    return crates


def pnpm_prod_tree(runner: Callable[..., str] = run) -> list:
    return json.loads(runner(["pnpm", "list", "--prod", "--json", "--depth", "Infinity"],
                             cwd=str(APP_ROOT)))


def prod_graph(tree: list, declared: dict | None = None) -> dict[tuple[str, str], dict]:
    """(name, version) -> {"path": Path, "children": set} from `pnpm list --prod --json`.

    `declared` is package.json's "dependencies": an empty listing while package.json declares
    dependencies means node_modules is missing, which must not read as "nothing ships"."""
    graph: dict[tuple[str, str], dict] = {}

    def walk(deps: dict | None) -> list[tuple[str, str]]:
        keys = []
        for name, info in sorted((deps or {}).items()):
            key = (name, info["version"])
            keys.append(key)
            entry = graph.setdefault(key, {"path": Path(info["path"]), "children": set()})
            entry["children"].update(walk(info.get("dependencies")))
        return keys

    roots = walk(tree[0].get("dependencies") if tree else None)
    missing = sorted(set(declared or {}) - {name for name, _ in roots})
    if missing:
        raise PackagingError(f"`pnpm list --prod` does not list {', '.join(missing)}; run "
                             "`pnpm install` in SheepStation/ first")
    return graph


def resolve_node_package(name: str, start: Path) -> Path:
    """Node's lookup: `<dir>/node_modules/<name>` for `start` and each of its ancestors."""
    for directory in [start, *start.parents]:
        candidate = directory / "node_modules" / name
        if (candidate / "package.json").is_file():
            return candidate.resolve()
    raise PackagingError(f"cannot find the npm package {name} from {start}")


def owning_package(path: Path) -> Path:
    """The nearest ancestor of a bundled file with a named, versioned package.json."""
    for directory in path.parents:
        manifest = directory / "package.json"
        if manifest.is_file():
            data = json.loads(manifest.read_text())
            if data.get("name") and data.get("version"):
                return directory
        if directory.name == "node_modules":
            break
    raise PackagingError(f"bundled module {path} belongs to no npm package")


def npm_dependency(package_dir: Path) -> AppDependency:
    data = json.loads((package_dir / "package.json").read_text())
    declared = data.get("license")
    if isinstance(declared, dict):
        declared = declared.get("type")
    author = data.get("author")
    people = [author] + list(data.get("contributors") or []) if author else list(data.get("contributors") or [])
    authors = [p.get("name", "") if isinstance(p, dict) else str(p) for p in people]
    repo = data.get("repository")
    return AppDependency(kind="npm", name=data["name"], version=data["version"], declared=declared,
                         root=package_dir, files=package_licence_files(package_dir),
                         authors=[a for a in authors if a],
                         repository=repo.get("url") if isinstance(repo, dict) else repo)


def shipped_npm(module_ids: list[str], graph: dict[tuple[str, str], dict],
                app_root: Path = APP_ROOT) -> tuple[list[AppDependency], list[tuple[str, str]]]:
    """(packages whose code is in the bundle, production packages that are not)."""
    app_root = app_root.resolve()
    bundled: dict[tuple[str, str], Path] = {}
    for raw in module_ids:
        module = raw.split("?", 1)[0]
        if module.startswith("\0"):
            virtual = module[1:]
            chain = next((c for prefix, c in BUNDLER_RUNTIME.items() if virtual.startswith(prefix)),
                         None)
            if chain is None:
                raise PackagingError(f"the bundle contains virtual module {virtual!r} and nothing "
                                     "says which package's code it is (BUNDLER_RUNTIME)")
            directory = app_root
            for name in chain:
                directory = resolve_node_package(name, directory)
        elif "/node_modules/" in module:
            directory = owning_package(Path(module)).resolve()
        else:
            if not Path(module).resolve().is_relative_to(app_root):
                raise PackagingError(f"the bundle contains {module}, outside SheepStation/ and "
                                     "outside node_modules; its licence is unknown")
            continue  # SheepStation's own source
        data = json.loads((directory / "package.json").read_text())
        bundled[(data["name"], data["version"])] = directory
    # Each bundled package's production closure: pre-bundled packages inline their dependencies.
    shipped = dict(bundled)
    queue = [key for key in bundled if key in graph]
    while queue:
        key = queue.pop()
        for child in graph[key]["children"]:
            if child not in shipped:
                shipped[child] = graph[child]["path"].resolve()
                queue.append(child)
    not_bundled = sorted(set(graph) - set(shipped))
    return [npm_dependency(path) for _, path in sorted(shipped.items())], not_bundled


def load_overrides(path: Path = APP_LICENCE_DATA / "overrides.json") -> dict:
    data = json.loads(path.read_text())
    return {"cargo": data.get("cargo", {}), "npm": data.get("npm", {})}


def apply_overrides(deps: list[AppDependency], overrides: dict,
                    texts: Path = APP_LICENCE_DATA / "texts") -> list[str]:
    """Attach an override to each package without a licence text; refuse any that has neither.

    Returns the names of overrides that were not needed (the package now ships its own text)."""
    problems, unused = [], []
    for dep in deps:
        entry = overrides.get(dep.kind, {}).get(dep.name)
        if any(is_licence_text(dep.root / f) for f in dep.files):
            if entry is not None:
                unused.append(f"{dep.kind} {dep.name}")
            continue
        where = f"{dep.kind} package {dep.name} {dep.version} ({dep.root})"
        if entry is None:
            problems.append(f"{where} publishes no licence text (declares {dep.declared!r}) and "
                            "has no entry in SheepStation/licences/overrides.json")
            continue
        if entry.get("declared") != dep.declared:
            problems.append(f"{where} now declares {dep.declared!r}, but licences/overrides.json "
                            f"was written for {entry.get('declared')!r}; re-check it")
            continue
        template = texts / f"{entry.get('use')}.txt"
        if not template.is_file():
            problems.append(f"{where}: licences/overrides.json elects {entry.get('use')!r}, and "
                            f"there is no {template}")
            continue
        holders = entry.get("holders") or ", ".join(
            re.sub(r"\s*<[^>]*>", "", a).strip() for a in dep.authors)
        if SPDX_PLACEHOLDER.search(template.read_text()) and not holders:
            problems.append(f"{where}: {entry['use']} needs a copyright holder and neither the "
                            "override nor the package names one")
            continue
        dep.override = dict(entry, holders=holders)
    if problems:
        raise PackagingError("refusing to ship a dependency without its licence text:\n  "
                             + "\n  ".join(problems))
    return unused


def override_texts(dep: AppDependency, texts: Path = APP_LICENCE_DATA / "texts") -> dict[str, str]:
    """File name -> content for a package covered by an override."""
    assert dep.override is not None
    licence = dep.override["use"]
    body = (texts / f"{licence}.txt").read_text()
    if dep.override.get("holders"):
        body = SPDX_PLACEHOLDER.sub(lambda _: dep.override["holders"], body, count=1)
    note = "\n".join([
        f"{dep.name} {dep.version}",
        "",
        "The published package carries no licence text of its own.",
        f"It declares the licence {dep.declared!r}; SheepStation uses it under {licence}.",
        f"{licence}.txt here is the standard SPDX text"
        + (f", with the copyright line filled in as: {dep.override['holders']}."
           if dep.override.get("holders") and SPDX_PLACEHOLDER.search(
               (texts / f"{licence}.txt").read_text()) else "."),
        f"Why: {dep.override.get('why', '')}",
        *([f"Source: {dep.repository}"] if dep.repository else []),
        "",
    ])
    return {f"{licence}.txt": body, "NOTICE-SheepStation.txt": note}


def copyleft_of(deps: list[AppDependency]) -> list[str]:
    return [f"{d.name} {d.version} ({d.declared})" for d in deps
            if d.declared and COPYLEFT.search(d.declared)]


def install_app_dependency_notices(app: Path, crates: list[AppDependency],
                                   npm: list[AppDependency],
                                   not_bundled: list[tuple[str, str]]) -> dict:
    """Write rust/, npm/, third-party.json and the README.txt section into a built app.

    Runs on the finished app (like `install_python`), because the npm set comes from the record
    the release build's own vite run wrote. The caller's final `codesign --deep` re-seals it."""
    licences = app / "Contents" / LICENCE_DIR
    index = licences / LICENCE_INDEX
    if not index.is_file():
        raise PackagingError(f"no {index}; the dylib licence step must have shipped it")
    for top in (RUST_DIR, NPM_DIR):
        if (licences / top).exists():
            shutil.rmtree(licences / top)
    manifest: dict = {"schema": 1, "issue": "#2549", "cargo_target": CARGO_TARGET,
                      "cargo": [], "npm": [],
                      "npm_not_bundled": [{"name": n, "version": v} for n, v in not_bundled]}
    files_written = 0
    for dep in crates + npm:
        target = licences / dep.bundle_dir
        shipped = []
        for rel in dep.files:
            out = target / rel
            out.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(dep.root / rel, out)
            shipped.append(rel)
        if dep.override is not None:
            target.mkdir(parents=True, exist_ok=True)
            for name, text in override_texts(dep).items():
                (target / name).write_text(text)
                shipped.append(name)
        for rel in shipped:
            (target / rel).chmod(0o644)
        files_written += len(shipped)
        manifest[dep.kind].append({
            "name": dep.name, "version": dep.version, "licence": dep.declared,
            "dir": dep.bundle_dir, "files": sorted(shipped),
            "override": dep.override["use"] if dep.override else None})
    (licences / DEP_MANIFEST).write_text(json.dumps(manifest, indent=1) + "\n")

    copyleft = copyleft_of(crates + npm)
    lines = [
        "SheepStation's own dependencies",
        "-------------------------------",
        "The SheepStation application (its executable in Contents/MacOS and the web frontend",
        "compiled into it) is built from the Rust crates and npm packages below. Each has a",
        "directory holding the licence files that package publishes. A package that publishes",
        "none holds the standard text of the licence it declares plus NOTICE-SheepStation.txt",
        "explaining which. third-party.json lists the same data in machine-readable form.",
        "",
        f"Rust crates compiled into the executable ({len(crates)}, {CARGO_TARGET}):",
        *[f"  {d.bundle_dir}/  {d.declared or 'licence undeclared'}" for d in crates],
        "",
        f"npm packages bundled into the frontend ({len(npm)}):",
        *[f"  {d.bundle_dir}/  {d.name} {d.version}  {d.declared or 'licence undeclared'}"
          for d in npm],
        "",
        *(["Copyleft licences among these (the files in each directory govern):",
           *[f"  {c}" for c in copyleft], ""] if copyleft else []),
    ]
    with index.open("a") as handle:
        handle.write("\n".join(lines) + "\n")
    return {"crates": len(crates), "npm": len(npm), "files": files_written,
            "overrides": sum(1 for d in crates + npm if d.override), "copyleft": copyleft}


def crates_in_binary(data: bytes) -> set[tuple[str, str]]:
    return {(m.group(1).decode(), m.group(2).decode()) for m in CRATE_SOURCE_PATH.finditer(data)}


def app_executable(app: Path) -> Path:
    import plistlib
    with (app / "Contents" / "Info.plist").open("rb") as handle:
        return app / "Contents" / "MacOS" / plistlib.load(handle)["CFBundleExecutable"]


def app_dependency_problems(app: Path,
                            metadata_loader: Callable[[], dict] = lambda: cargo_metadata(offline=True),
                            prod_loader: Callable[[], list] = pnpm_prod_tree) -> list[str]:
    """Developer-only launch dependencies and shipped crates/packages without a notice in `app`.

    Three checks, in falling order of independence from the packaging step itself:
      1. every crate whose source path rustc embedded in the executable (panic locations) has a
         notice -- evidence from the shipped binary, though it misses crates that never panic;
      2. every crate and production npm package the checkout's Cargo.lock / pnpm-lock resolve to
         has a notice (or, for npm, was recorded as not bundled) -- so it needs cargo and pnpm,
         and an app built from an older checkout fails it;
      3. every entry in third-party.json has a licence text and a README.txt line."""
    licences = app / "Contents" / LICENCE_DIR
    manifest_path = licences / DEP_MANIFEST
    if not manifest_path.is_file():
        return [f"no {manifest_path.relative_to(app)}: SheepStation's own crates and npm "
                "packages have no notices (#2549)"]
    manifest = json.loads(manifest_path.read_text())
    index = licences / LICENCE_INDEX
    index_text = index.read_text(errors="replace") if index.is_file() else ""
    problems = []
    for kind in ("cargo", "npm"):
        for entry in manifest.get(kind, []):
            directory = licences / entry["dir"]
            if not any(is_licence_text(directory / f) for f in entry.get("files", [])):
                problems.append(f"{LICENCE_DIR}/{entry['dir']}/ has no licence text")
            if f"{entry['dir']}/" not in index_text:
                problems.append(f"{entry['dir']} has no entry in {LICENCE_DIR}/{LICENCE_INDEX}")
    noticed = {kind: {(e["name"], e["version"]) for e in manifest.get(kind, [])}
               for kind in ("cargo", "npm")}

    try:
        executable = app_executable(app)
        data = executable.read_bytes()
        # A local feature build can share the release profile. Its controller
        # depends on a build-host checkout and must never ship in the app.
        if any(marker in data for marker in (
            b"NS_UNCLASSIC_KIT", b"/unclassic/debian/provision.py",
            b"/unclassic/supervisor/Cargo.toml",
        )):
            problems.append(f"Contents/MacOS/{executable.name} contains the Unclassic development bridge")
        witnessed = crates_in_binary(data)
    except (OSError, KeyError, ValueError) as error:
        problems.append(f"cannot read the app executable to check its crates: {error}")
    else:
        if not witnessed:
            problems.append(f"no crate source paths in Contents/MacOS/{executable.name}; the "
                            "binary check is blind (built with trim-paths?)")
        for name, version in sorted(witnessed - noticed["cargo"]):
            problems.append(f"Contents/MacOS/{executable.name} contains crate {name} {version}, "
                            "which has no licence notice")

    try:
        expected = {c.key for c in shipped_crates(metadata_loader())}
    except (PackagingError, ValueError, OSError, KeyError) as error:
        problems.append(f"cannot list the crates Cargo.lock resolves to: {error}")
    else:
        problems += [f"crate {n} {v} (Cargo.lock) has no licence notice in this app"
                     for n, v in sorted(expected - noticed["cargo"])]
    try:
        declared = json.loads((APP_ROOT / "package.json").read_text()).get("dependencies")
        graph = prod_graph(prod_loader(), declared)
    except (PackagingError, ValueError, OSError, KeyError) as error:
        problems.append(f"cannot list the production npm packages: {error}")
    else:
        recorded = noticed["npm"] | {(e["name"], e["version"])
                                     for e in manifest.get("npm_not_bundled", [])}
        problems += [f"npm package {n} {v} (pnpm-lock, production) has no licence notice and "
                     "is not recorded as unbundled" for n, v in sorted(set(graph) - recorded)]
    return problems


def build(overlay_path: Path, env: dict[str, str] | None = None) -> None:
    merged_env = {**os.environ, **(env or {}), "MACOSX_DEPLOYMENT_TARGET": RELEASE_MACOS_TARGET}
    if "RUSTC_WRAPPER" not in merged_env and shutil.which("sccache", path=merged_env.get("PATH")):
        merged_env["RUSTC_WRAPPER"] = "sccache"
        merged_env.setdefault("CARGO_INCREMENTAL", "0")
    argv = ["pnpm", "exec", "tauri", "build",
            "--bundles", "app", "--config", str(overlay_path)]
    print("+ " + " ".join(argv), flush=True)
    if subprocess.run(argv, cwd=APP_ROOT, env=merged_env).returncode != 0:
        raise PackagingError("tauri build failed")
    bridge_argv = ["cargo", "build", "--locked", "--release", "-p", "sheepstation-core", "--bin", MCP_BRIDGE_NAME]
    print("+ " + " ".join(bridge_argv), flush=True)
    if subprocess.run(bridge_argv, cwd=APP_ROOT / "src-tauri", env=merged_env).returncode != 0:
        raise PackagingError(f"cargo build for {MCP_BRIDGE_NAME} failed")


def bundle_mcp_bridge(app: Path) -> None:
    built = APP_ROOT / "src-tauri" / "target" / "release" / MCP_BRIDGE_NAME
    if not built.is_file():
        raise PackagingError(f"built {MCP_BRIDGE_NAME} missing at {built}")
    dest = app / "Contents" / "MacOS" / MCP_BRIDGE_NAME
    dest.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(built, dest)
    dest.chmod(0o755)


def source_offer_gate(args: argparse.Namespace) -> tuple[str, str, str]:
    """Resolve and check the release tag and source offer; return (tag, url, offer kind)."""
    release_tag = resolve_release_tag(args.release_tag, app_version())
    source_url, explicit_offer = resolve_source_offer(args.source_offer_url)
    if not explicit_offer:
        check_source_offer(source_url, release_tag)
        offer = OFFER_PUBLIC
        print(f"source offer: {source_url} tag {release_tag} (publicly reachable)")
    elif GITHUB_REPO_URL.match(source_url):
        check_source_offer(source_url, release_tag, public=False)
        offer = OFFER_OVERRIDE_VERIFIED
        print(f"source offer: {source_url} tag {release_tag} (override, verified with gh; "
              "NOT checked for public reachability -- for a pre-cutover private build only)")
    else:
        offer = OFFER_OVERRIDE_UNVERIFIED
        print(f"source offer: {source_url} tag {release_tag} (override, NOT verified: not a "
              "GitHub repository; the README says so)")
    print(f"release zip name: SheepStation-{release_tag}-macos-arm64.zip")
    return release_tag, source_url, offer


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--emulator", type=Path, default=DEFAULT_EMULATOR,
                        help="SheepShaver binary to bundle (default: the checkout build)")
    parser.add_argument("--unar", type=Path, default=None,
                        help="unar binary to bundle into Contents/MacOS/unar (default: Homebrew unar)")
    parser.add_argument("--stage-dir", type=Path, default=DEFAULT_STAGE)
    parser.add_argument("--out", type=Path, default=DEFAULT_OUT,
                        help="where the finished SheepStation.app is moved")
    parser.add_argument("--stage-only", action="store_true",
                        help="stage the engine and write the overlay, but do not build")
    parser.add_argument("--verify", type=Path, metavar="APP",
                        help="only verify an existing SheepStation.app")
    parser.add_argument("--cellar-override", type=Path, default=None,
                        help="optional directory named 'Cellar' carrying isolated formula kegs "
                             "(e.g. macOS 26.2 bottles) that override matching host Homebrew kegs "
                             f"(default: ${CELLAR_OVERRIDE_ENV} when non-empty)")
    parser.add_argument("--source-offer-url", default=None,
                        help="where the GPL source offer points (default: "
                             f"${SOURCE_OFFER_ENV}, else {REPO_URL}, which must be publicly "
                             "reachable). For pre-cutover private builds: a GitHub repository is "
                             "checked with your gh credentials for the release tag; any other https "
                             "URL is recorded as unverified and the README says so")
    parser.add_argument("--release-tag", default=None,
                        help=f"the release being packaged (default: ${RELEASE_TAG_ENV}; required), "
                             "e.g. v0.1.0-alpha.4: the same string that names the release zip. "
                             "The source offer points at it, so it must exist")
    parser.add_argument("--sheepssl-sources", type=Path, default=None,
                        help="directory holding the pinned SheepSSL tarballs (default: "
                             f"${SHEEPSSL_DEPS_ROOT_ENV}/dl, else ~/Library/Caches/SheepStation/"
                             "sheepssl-deps/dl, where build-gnutls.sh downloads them)")
    parser.add_argument("--sheepssl-prefix", type=Path, default=None,
                        help="the SheepSSL prefix the engine linked, checked for the release "
                             "floor (default: read from the checkout's SheepShaver Makefile when "
                             "--emulator is the checkout build)")
    parser.add_argument("--guest-tools-bundle", type=Path, default=DEFAULT_GUEST_TOOLS_BUNDLE,
                        help="Guest Tools bundle to ship as Contents/Resources/guest-tools "
                             "(default: make-guest-tools-disc.py --release-bundle output)")
    parser.add_argument("--upgrade-disc-bundle", type=Path, default=DEFAULT_UPGRADE_DISC_BUNDLE,
                        help="Upgrade Disc bundle to ship as Contents/Resources/upgrade-disc "
                             "(default: build-upgrade-disc.py output)")
    parser.add_argument("--check-sheepssl-deps", type=Path, metavar="PREFIX",
                        help="only check a SheepSSL prefix (pinned stamp, every archive member "
                             f"minos <= {RELEASE_MACOS_TARGET}), then exit (build-release.sh)")
    parser.add_argument("--preflight", action="store_true",
                        help="only resolve and check the release tag and GPL source offer, then "
                             "exit (build-release.sh runs this before the engine build)")
    parser.add_argument("--signing-identity", default="-",
                        help="codesign identity for bottom-up signing (default: '-' ad-hoc)")
    args = parser.parse_args(argv)

    try:
        if args.preflight:
            source_offer_gate(args)
            return 0
        if args.check_sheepssl_deps:
            problems, summary = sheepssl_prefix_problems(args.check_sheepssl_deps,
                                                         expected_sheepssl_stamp())
            for problem in problems:
                print(f"SHEEPSSL-DEPS FAIL: {problem}")
            print(f"SHEEPSSL-DEPS {'FAIL' if problems else 'PASS'}: {args.check_sheepssl_deps} ({summary})")
            return 1 if problems else 0
        if args.verify:
            problems = verify_app(args.verify)
            for problem in problems:
                print(f"VERIFY FAIL: {problem}")
            print(f"VERIFY {'FAIL' if problems else 'PASS'}: {args.verify}")
            return 1 if problems else 0

        if sys.platform != "darwin":
            raise PackagingError("release packaging needs macOS (otool, install_name_tool, codesign)")
        cellar_override = resolve_cellar_override(args.cellar_override)
        emulator = args.emulator
        if not emulator.is_file():
            raise PackagingError(f"no emulator at {emulator}; run `make build-ss` in SheepShaver/ first")
        if not has_engine_marker(emulator):
            # The app would ship an engine and then warn about it on every launch.
            raise PackagingError(
                f"{emulator} lacks the NewSheep engine marker ({ENGINE_MARKER.decode()}); it is "
                "an upstream or pre-#2529 build. Rebuild with `make build-ss` in SheepShaver/.")
        if not has_sheepssl_capability(emulator):
            # Release builds ship SheepSSL (#3757): the app would otherwise show the setting as
            # unavailable on every Mac.
            raise PackagingError(
                f"{emulator} lacks the SheepSSL capability marker ({SHEEPSSL_CAPABILITY.decode()}); "
                "it was built without --with-sheepssl. Build with tools/build-release.sh.")
        auto_state = sheepssl_auto_state(emulator)
        if auto_state is None:
            raise PackagingError(
                f"{emulator} lacks a unique SheepSSL Automatic-default marker "
                "(NewSheep-Engine-SheepSSL-Auto/on|off); rebuild with tools/build-release.sh.")
        simplify_state = sheepssl_simplify_state(emulator)
        if simplify_state is None:
            raise PackagingError(
                f"{emulator} lacks the HTML simplifier markers ({SHEEPSSL_SIMPLIFY_CAPABILITY.decode()} "
                "and one NewSheep-Engine-SheepSSL-Simplify-Auto/on|off, #47); it predates the "
                "simplifier setting. Rebuild with tools/build-release.sh.")
        if simplify_state != "on":
            raise PackagingError(f"{emulator} {SIMPLIFY_AUTO_OFF_REFUSAL}")
        print(f"SheepSSL capability: {SHEEPSSL_CAPABILITY.decode()} (auto={auto_state}; "
              f"simplify auto={simplify_state})")
        sheepssl_prefix = args.sheepssl_prefix
        if sheepssl_prefix is None and emulator.resolve() == DEFAULT_EMULATOR.resolve():
            sheepssl_prefix = linked_sheepssl_prefix(DEFAULT_EMULATOR.parent / "Makefile")
            if sheepssl_prefix is None:
                raise PackagingError(f"{DEFAULT_EMULATOR.parent / 'Makefile'} names no SheepSSL "
                                     "prefix; configure with tools/build-release.sh")
        if sheepssl_prefix is not None:
            problems, summary = sheepssl_prefix_problems(sheepssl_prefix, expected_sheepssl_stamp())
            if problems:
                raise PackagingError("the SheepSSL prefix the engine linked is not a release "
                                     "build:\n  " + "\n  ".join(problems))
            print(f"SheepSSL prefix: {sheepssl_prefix} ({summary})")
        else:
            print("SheepSSL prefix: NOT CHECKED (--emulator is not the checkout build and no "
                  "--sheepssl-prefix was given); the archives' minos is unverified")
        unar = find_unar(args.unar)

        # The GPL source offer must resolve before anything is staged (see SOURCE_OFFER_ENV).
        # build-release.sh already ran this as --preflight before the engine build; it is repeated
        # here so a direct package-release.py run is gated too, and so the README binds to the
        # answer at staging time rather than one from minutes earlier.
        release_tag, source_url, offer = source_offer_gate(args)

        # SheepSSL's notices and source come from its pinned tarballs: checked here, before the
        # long build.
        ssl_sources = sheepssl_sources()
        ssl_tarballs = sheepssl_tarballs(ssl_sources, args.sheepssl_sources
                                         or sheepssl_deps_root() / "dl")

        # SheepStation's own crates (#2549): resolved and checked for licence texts now, so a
        # crate without one stops packaging before the long tauri build. The npm set needs the
        # release build's own bundle record and is resolved after it.
        overrides = load_overrides()
        crates = shipped_crates(cargo_metadata())
        unused = apply_overrides(crates, overrides)
        npm_graph = prod_graph(pnpm_prod_tree(),
                               json.loads((APP_ROOT / "package.json").read_text()).get("dependencies"))

        plan = plan_closure(emulator, cellar_override=cellar_override)
        unar_plan = plan_closure(unar, cellar_override=cellar_override)
        helper_extra_bins, helper_extra_files = discover_host_service_helpers(emulator)
        helper_extra_plans = {
            rel: plan_closure(path, cellar_override=cellar_override)
            for rel, path in sorted(helper_extra_bins.items())
        }
        all_plans = [plan, unar_plan, *helper_extra_plans.values()]
        for p in all_plans:
            for name in sorted(p.dylibs):
                if FORBIDDEN_GPLV2_DYLIB_RE.search(name):
                    raise PackagingError(
                        f"refusing to bundle Frameworks/{name}: forbidden under #3740 GPLv2 release policy"
                    )
            for src, edits in p.rewrites.items():
                for ref, _ in edits:
                    if FORBIDDEN_GPLV2_DYLIB_RE.search(Path(ref).name) or FORBIDDEN_GPLV2_DYLIB_RE.search(ref):
                        raise PackagingError(
                            f"refusing to stage {src} linking {ref}: forbidden under #3740 GPLv2 release policy"
                        )
        all_minos: dict[Path, str] = {}
        for p in all_plans:
            all_minos.update(p.minos)
        minos = RELEASE_MACOS_TARGET
        newer = [(str(path), value) for path, value in all_minos.items()
                 if version_key(value) > version_key(RELEASE_MACOS_TARGET)]
        if newer:
            raise PackagingError(
                f"release requires minos <= {RELEASE_MACOS_TARGET}: {newer}; "
                "rebuild with pnpm build:release, replace incompatible dependencies, "
                f"or pass --cellar-override / set {CELLAR_OVERRIDE_ENV} to a macOS {RELEASE_MACOS_TARGET} Cellar"
            )
        staged = stage(
            plan,
            args.stage_dir,
            extra_executables={f"MacOS/{UNAR_NAME}": unar_plan},
            helper_extra_executables=helper_extra_plans,
            helper_extra_files=helper_extra_files,
        )
        all_dylibs = dict(plan.dylibs)
        all_dylibs.update(unar_plan.dylibs)
        for p in helper_extra_plans.values():
            all_dylibs.update(p.dylibs)
        if helper_extra_plans:
            print(f"staged host-service helpers: {', '.join(sorted(helper_extra_plans))}")
        licences = stage_licences(all_dylibs, args.stage_dir,
                                  executables={f"MacOS/{UNAR_NAME}": unar},
                                  source_url=source_url, release_tag=release_tag, offer=offer)
        licences.update(stage_sheepssl_licences(ssl_sources, ssl_tarballs, args.stage_dir,
                                                release_tag=release_tag))
        guest_tools = stage_guest_tools(args.guest_tools_bundle, args.stage_dir)
        upgrade_disc = stage_upgrade_disc(args.upgrade_disc_bundle, args.stage_dir)
        staged.update(licences)
        staged.update(guest_tools)
        staged.update(upgrade_disc)
        overlay_path = args.stage_dir / "tauri.release.conf.json"
        overlay_path.write_text(json.dumps(overlay(staged, minos), indent=2) + "\n")
        if cellar_override is not None:
            print(f"cellar override: {cellar_override}")
        print(f"staged {emulator} with {len(plan.dylibs)} dylib(s): "
              f"{', '.join(sorted(plan.dylibs)) or 'none'}")
        print(f"licence notices: {len(licences)} file(s) under Contents/{LICENCE_DIR}/")
        print(f"minimum macOS (newest minos in the closure): {minos or 'unrecorded'}")
        print(f"overlay: {overlay_path}")
        print(f"Rust crates with licence notices: {len(crates)} "
              f"({sum(1 for c in crates if c.override)} via licences/overrides.json); "
              "npm notices are added after the build")
        if args.stage_only:
            return 0

        modules_record = args.stage_dir / "bundled-modules.json"
        modules_record.unlink(missing_ok=True)
        build(overlay_path, env={BUNDLED_MODULES_ENV: str(modules_record)})
        if not modules_record.is_file():
            raise PackagingError(f"the release frontend build wrote no {modules_record}; the npm "
                                 "packages it bundled are unknown (vite.config.ts plugin, #2549)")
        if not TAURI_APP.is_dir():
            raise PackagingError(f"tauri build reported success but {TAURI_APP} is missing")
        args.out.mkdir(parents=True, exist_ok=True)
        final = args.out / TAURI_APP.name
        if final.exists():
            shutil.rmtree(final)
        shutil.move(str(TAURI_APP), str(final))
        bundle_mcp_bridge(final)
        npm, not_bundled = shipped_npm(json.loads(modules_record.read_text()), npm_graph)
        unused += apply_overrides(npm, overrides)
        notices = install_app_dependency_notices(final, crates, npm, not_bundled)
        print(f"own-dependency notices: {notices['crates']} Rust crate(s), {notices['npm']} npm "
              f"package(s), {notices['files']} file(s), {notices['overrides']} via overrides")
        for item in notices["copyleft"]:
            print(f"  copyleft: {item}")
        if not_bundled:
            print("  production npm packages not in the bundle: "
                  + ", ".join(f"{n} {v}" for n, v in not_bundled))
        for item in unused:
            print(f"  note: licences/overrides.json entry for {item} is no longer needed")
        # Notarization-safe bottom-up seal: helper receives JIT entitlements, outer app does not.
        sign_app_bottom_up(final, identity=args.signing_identity)
        problems = verify_app(final)
        for problem in problems:
            print(f"VERIFY FAIL: {problem}")
        if problems:
            return 1
        print(f"VERIFY PASS: {final}")
        sources_tar = write_sheepssl_source_archive(args.out, release_tag, ssl_sources, ssl_tarballs)
        print(f"SheepSSL corresponding source (attach to the {release_tag} release): {sources_tar}")
        if args.signing_identity == "-":
            print("Signed ad hoc only: not notarised, so a downloaded copy needs its quarantine "
                  "cleared (see SheepStation/README.md).")
        return 0
    except PackagingError as error:
        print(f"package-release: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
