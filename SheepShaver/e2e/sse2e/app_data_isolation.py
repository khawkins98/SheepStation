"""Keep packaged-WebView UI runs out of the maintainer's real SheepStation data (#3712).

WHY (technical): a UI run starts the real `SheepStation.app` (ui-test build, same bundle id) with
`--ui-acceptance --library <work>/VMs`. That override moved the VM library, but two other stores
still pointed at the real user's folders:

- the staged-media cache: Insert runs `sheep stage`, whose default cache is
  `~/Library/Application Support/SheepStation/staged`. A ~600 MB ISO copy was left there per run,
  named by a hash of its output, so runs did not even share it. The app now passes its own
  `staged_cache_dir()`, which follows the library (`<work>/staged`).
- the WebKit store (localStorage, caches) for `com.allaboutken.sheepstation`, which is the real
  app's own. `test/webview/wdio.conf.ts` now gives the app `CFFIXED_USER_HOME=<work>/ui-test-app-home`,
  which macOS Foundation (and so WebKit) uses as the home directory, without changing `$HOME`
  for the `sheep` tools the app runs.

Plain terms: a test run must not fill the maintainer's disk or edit a real user's app data, and a
stray `SheepStation/` folder also broke the README's manual SiliconSheep -> SheepStation move.

This module is the harness side: the per-run paths, their cleanup, and a before/after listing of
the real folders taken around the WebDriver run.

HARD vs WARN (#3715 review). The listing cannot tell which process made a change, and on a shared
host other runs (checkouts that predate this fix) and the real app write the WebKit store, the ROM
cache and the bundle-id folders. A hard gate on those would be flaky. So:
- HARD: a new or changed entry under `Application Support/SheepStation/staged` -- the exact leak
  fixed here; only `sheep stage` / `catalog resolve` without `--cache-dir` writes there. The
  runner reports it as a HARNESS failure (FATAL-HARNESS), never as a product result.
- WARN: everything else, named path by path, so a reader can see it without the run failing.
"""
from __future__ import annotations

import os
import shutil
import tempfile
from dataclasses import dataclass, field
from pathlib import Path

BUNDLE_ID = "com.allaboutken.sheepstation"
APP_HOME_DIRNAME = "ui-test-app-home"   # must match test/webview/app-data.ts
APP_HOME_ENV = "NS_SHEEPSTATION_UI_TEST_APP_HOME"   # app-data.ts UI_TEST_APP_HOME_ENV
# Written by wdio.conf.ts ONLY into an app home it created itself this run (app-data.ts
# UI_TEST_APP_HOME_MARKER). Cleanup deletes an app home only when this file is there.
APP_HOME_MARKER = ".sheepstation-ui-test-app-home"
STAGED_DIRNAME = "staged"               # staged_cache_dir(): <library parent>/staged


def real_app_paths(home: Path | None = None) -> list[Path]:
    """The real per-user locations SheepStation (or its WebKit store) writes."""
    lib = (home or Path.home()) / "Library"
    return [
        lib / "Application Support" / "SheepStation",
        lib / "Caches" / "SheepStation",
        lib / "Application Support" / BUNDLE_ID,
        lib / "Caches" / BUNDLE_ID,
        lib / "WebKit" / BUNDLE_ID,
        lib / "HTTPStorages" / BUNDLE_ID,
        lib / "HTTPStorages" / f"{BUNDLE_ID}.binarycookies",
        lib / "Saved Application State" / f"{BUNDLE_ID}.savedState",
        lib / "Preferences" / f"{BUNDLE_ID}.plist",
        lib / "Caches" / "NewSheep" / "nvram-creator",
    ]


def real_staged_dir(home: Path | None = None) -> Path:
    return (home or Path.home()) / "Library" / "Application Support" / "SheepStation" / STAGED_DIRNAME


Snapshot = dict[str, tuple[str, int, int]]


def snapshot(paths: list[Path]) -> Snapshot:
    """(kind, size, mtime_ns) for every path under `paths`; absent roots are recorded as absent."""
    out: Snapshot = {}
    for root in paths:
        try:
            st = root.lstat()
        except FileNotFoundError:
            continue
        except OSError:
            out[str(root)] = ("unreadable", 0, 0)
            continue
        if not root.is_dir() or root.is_symlink():
            out[str(root)] = ("file", st.st_size, st.st_mtime_ns)
            continue
        out[str(root)] = ("dir", 0, st.st_mtime_ns)
        for dirpath, dirnames, filenames in os.walk(root):
            for name in dirnames + filenames:
                path = Path(dirpath) / name
                try:
                    pst = path.lstat()
                except OSError:
                    continue
                kind = "dir" if path.is_dir() and not path.is_symlink() else "file"
                out[str(path)] = (kind, pst.st_size if kind == "file" else 0, pst.st_mtime_ns)
    return out


def changes(before: Snapshot, after: Snapshot) -> list[str]:
    lines = []
    for path in sorted(set(before) | set(after)):
        if path not in before:
            lines.append(f"created {path}")
        elif path not in after:
            lines.append(f"removed {path}")
        elif before[path] != after[path]:
            lines.append(f"changed {path}")
    return lines


@dataclass
class IsolationReport:
    hard: list[str] = field(default_factory=list)
    warnings: list[str] = field(default_factory=list)

    def lines(self, limit: int = 20) -> list[str]:
        out = []
        if self.hard:
            out.append("FATAL-HARNESS: ISOLATION FAIL: the UI run wrote a staged copy into the real "
                       "~/Library/Application Support/SheepStation/staged (#3712). Not a product result.")
            out += [f"  {line}" for line in self.hard[:limit]]
        if self.warnings:
            out.append(f"ISOLATION WARNING: {len(self.warnings)} real SheepStation path(s) changed during "
                       "the run. Another run on this host, or the real app, writes these too, so this "
                       "does not fail the run:")
            out += [f"  {line}" for line in self.warnings[:limit]]
            if len(self.warnings) > limit:
                out.append(f"  ... and {len(self.warnings) - limit} more")
        return out


def compare(before: Snapshot, after: Snapshot, home: Path | None = None) -> IsolationReport:
    staged = str(real_staged_dir(home))
    report = IsolationReport()
    for line in changes(before, after):
        verb, path = line.split(" ", 1)
        under_staged = path == staged or path.startswith(staged + os.sep)
        # A new entry, or a changed FILE. A directory's own mtime moves when an old entry is
        # removed (e.g. by the user clearing the cache), which is not a leak.
        leaked = verb == "created" or (verb == "changed" and after[path][0] == "file")
        if under_staged and leaked:
            report.hard.append(line)
        else:
            report.warnings.append(line)
    return report


def removal_refusal(target: Path, roots: list[Path], *, home: Path | None = None,
                    require_marker: bool = False) -> str | None:
    """Why `target` must NOT be deleted, or None when it is safe.

    WHY (#3715 review): NS_SHEEPSTATION_UI_TEST_APP_HOME is a free-form path; a mistaken value
    (`$HOME`, `~/Library`, `/`) handed straight to rmtree would delete a real user's data. So,
    after resolving symlinks: never `/`, `$HOME` or any ancestor of `$HOME`; only a path strictly
    inside one of `roots` (this run's work dir, or the temp root); and for an app home, only one
    carrying the marker that wdio.conf.ts writes into an app home it created itself this run.
    """
    try:
        resolved = target.resolve()
    except OSError as exc:
        return f"cannot resolve {target}: {exc}"
    real_home = (home or Path.home()).resolve()
    if resolved == Path(resolved.anchor):
        return f"{target} resolves to the filesystem root"
    if resolved == real_home or real_home.is_relative_to(resolved):
        return f"{target} resolves to $HOME or one of its ancestors ({resolved})"
    inside = [root.resolve() for root in roots]
    if not any(resolved != root and resolved.is_relative_to(root) for root in inside):
        return f"{target} resolves outside this run's roots ({resolved})"
    if require_marker and not (resolved / APP_HOME_MARKER).is_file():
        return f"{target} was not created by this run's harness (no {APP_HOME_MARKER})"
    return None


def cleanup_run_data(work: Path, environ: dict[str, str] | None = None, *,
                     home: Path | None = None, temp_root: Path | None = None,
                     ) -> tuple[list[Path], list[str]]:
    """Remove this run's isolated app home and staged cache (the large, never-reused parts),
    including an app home pinned with NS_SHEEPSTATION_UI_TEST_APP_HOME, but only where
    `removal_refusal` allows it. Returns (removed, refusals)."""
    env = os.environ if environ is None else environ
    tmp = temp_root or Path(tempfile.gettempdir())
    targets: list[tuple[Path, list[Path], bool]] = [
        (work / APP_HOME_DIRNAME, [work], True),
        (work / STAGED_DIRNAME, [work], False),
    ]
    if env.get(APP_HOME_ENV):
        targets.append((Path(env[APP_HOME_ENV]).expanduser(), [work, tmp], True))
    removed: list[Path] = []
    refusals: list[str] = []
    for target, roots, marker in targets:
        if not target.exists() or target.is_symlink() and not target.is_dir():
            continue
        refusal = removal_refusal(target, roots, home=home, require_marker=marker)
        if refusal:
            refusals.append(f"ISOLATION CLEANUP REFUSED: {refusal}")
            continue
        shutil.rmtree(target.resolve(), ignore_errors=True)
        removed.append(target)
    return removed, refusals
