"""Pristine-disk-per-run + prefs rendering (test isolation)."""
from __future__ import annotations

import os
import re
import shutil
import stat
import subprocess
import tempfile
import time
from pathlib import Path


def appsdisk_line(apps_copy: str | None) -> str:
    """The optional second 'disk' prefs line that attaches an apps volume (empty if none)."""
    return f"disk {apps_copy}" if apps_copy else ""


def render_prefs(template: Path, out_path: Path, **fields) -> Path:
    """Render a checked-in prefs template, substituting `{field}` placeholders.

    Works for both the disk template (rom/disk/vncport) and the ISO template
    (rom/cdrom/vncport). Uses targeted `.replace()` rather than `str.format()` so a
    stray brace anywhere in the template (e.g. in a comment) can never raise.

    Any `{appsdisk_line}` placeholder left unsubstituted by the caller (i.e. not passed
    as a kwarg) is stripped to an empty string so existing single-disk callers are
    unaffected by the new placeholder in test.prefs.template.
    """
    text = template.read_text()
    for key, value in fields.items():
        text = text.replace("{" + key + "}", str(value))
    # Strip any unfilled optional placeholder — keeps single-disk callers clean.
    text = text.replace("{appsdisk_line}", "")
    # NS_E2E_SOUND=1 opts a run into guest audio (the templates pin `nosound true` so
    # routine runs stay silent on a shared host). Mirrors ss-slot-boot.sh's handling;
    # only an exact "1" arms it and only the `nosound` line changes.
    if os.environ.get("NS_E2E_SOUND") == "1":
        text = re.sub(r"(?m)^nosound[ \t].*$", "nosound false", text)
    out_path.write_text(text)
    return out_path


def copy_pristine(master: Path, dest_dir: Path) -> Path:
    """Copy the pristine master disk to a fresh per-run path; return the copy.

    Each run starts from the clean master so a force-killed dirty working copy is
    discarded, never carried into the next boot (breaks the dirty->repair-prompt loop).
    """
    dest_dir.mkdir(parents=True, exist_ok=True)
    run_copy = dest_dir / master.name
    # APFS clonefile (`cp -c`): instant, copy-on-write — the per-run copy is free regardless of
    # the image's logical size. Falls back to a real byte copy off APFS (e.g. Linux/CI).
    try:
        subprocess.run(["cp", "-c", str(master), str(run_copy)], check=True)
    except (subprocess.CalledProcessError, FileNotFoundError):
        shutil.copyfile(master, run_copy)
    # Loudly signal the disk-safety guarantee on every run: the emulator boots THIS throwaway copy,
    # never the master, so the master image can never be dirtied/corrupted (even on a force-kill).
    print(f"  \U0001f6e1  disk-safety: booting a pristine per-run copy of {master.name!r} "
          f"(clonefile -> {run_copy}); your master image is never opened for write.", flush=True)
    return run_copy


# ---------------------------------------------------------------------------
# Per-run artifact-dir isolation (parallel gates across boot slots).
#
# The writable-volumes / hle-disk / volume-rust-client gates used to rmtree() ONE
# fixed artifact dir (e.g. /tmp/e2e-writable-volumes) at startup — the dir that
# holds their HFS fixtures AND the per-run system.dsk clone. Two runs in two
# different slots therefore aimed at the SAME path, so the second run's startup
# rmtree destroyed the first run's live disk mid-boot. Agents worked around it by
# hand-serializing every gate on that one path. The boot-slot system already
# isolates the emulator side (prefs, NVRAM, VNC port, RPC socket, boot.log); this
# is the disk/fixture side of the same isolation, so the gates can run in parallel.
# ---------------------------------------------------------------------------

# Every directory this module may delete carries this regular-file marker. Path
# containment alone is insufficient for a caller-supplied artifact root: it could
# contain an old directory belonging to something else.
ARTIFACT_SENTINEL = ".ns-e2e-artifact-root"


def _write_artifact_sentinel(directory: Path, kind: str) -> None:
    (directory / ARTIFACT_SENTINEL).write_text(
        f"NewSheep e2e {kind} artifact directory; safe for sse2e.disk to delete.\n")

def allocate_artifact_dir(parent: Path, tag: str = "run") -> Path:
    """Allocate a UNIQUE per-run artifact directory under a stable `parent`.

    `tempfile.mkdtemp` is atomic, so concurrent gate runs never collide even when
    they allocate at the same instant. The stable parent keeps every run's
    evidence discoverable under one root (unchanged from the old fixed path);
    only the per-run leaf is unique.
    """
    parent = Path(parent)
    parent.mkdir(parents=True, exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix=f"{tag}-", dir=str(parent))).resolve()
    _write_artifact_sentinel(directory, "per-run")
    return directory


def keep_artifacts_requested() -> bool:
    """Whether NS_E2E_KEEP_ARTIFACTS asks a run to preserve its dir on success."""
    return os.environ.get("NS_E2E_KEEP_ARTIFACTS", "").strip().lower() in (
        "1", "true", "yes", "on")


def _sentinel_is_ours(directory: Path) -> bool:
    """True only if `directory` holds our sentinel as a REGULAR FILE.

    Uses lstat (never follows symlinks): a non-empty precious dir could otherwise
    be seeded with a SYMLINK named .ns-e2e-artifact-root pointing at any file, and a
    following is_file() would call the dir ours and wipe it. A symlink lstat's as
    S_ISLNK, so it never qualifies."""
    try:
        st = os.lstat(directory / ARTIFACT_SENTINEL)
    except OSError:
        return False
    return stat.S_ISREG(st.st_mode)


def _casefold(p: Path) -> str:
    """Case-insensitive path key. os.path.normcase is a no-op on darwin/posix, so
    fold explicitly — the mac FS is case-insensitive, and /USERS or /private/TMP
    must not evade the root checks below."""
    return str(p).casefold()


def reset_pinned_dir(path: Path) -> Path:
    """Wipe-and-recreate an EXPLICITLY pinned --artifact-dir, refusing to touch
    anything that is not demonstrably OURS.

    A denylist of system paths is whack-a-mole: it misses ~/Documents, ~/.ssh,
    /Users/<other>, /Volumes/<vol>/*, /opt/homebrew, wrong-case spellings, etc. So
    the primary rule is OWNERSHIP, not path shape: we may wipe a pinned dir only if
      * it does not exist yet, or
      * it is empty, or
      * it carries our ARTIFACT_SENTINEL marker (i.e. a previous run created it).
    A dir that exists, is non-empty, and lacks our marker is someone's real data —
    REFUSED. That single rule covers every vector above generically. We then drop the
    sentinel so subsequent runs recognise the dir as ours (the legit CI flow: first
    run creates dir+sentinel, later runs see the sentinel and are allowed).

    Belt-and-suspenders on top: never the filesystem/home root itself or an ancestor
    of $HOME/cwd, compared case-insensitively, so a forged sentinel on `/` can't help.
    """
    path = Path(path).expanduser().resolve()
    home = Path.home().resolve()
    cwd = Path.cwd().resolve()

    # Absolute refusals: roots and ancestors that can never be an artifact dir,
    # regardless of contents or a (forged) sentinel. Case-insensitive.
    forbidden = {_casefold(Path(path.anchor)), _casefold(home), _casefold(cwd)}
    forbidden.update(_casefold(a) for a in home.parents)
    forbidden.update(_casefold(a) for a in cwd.parents)
    if _casefold(path) in forbidden:
        raise ValueError(
            f"refusing to reset pinned artifact dir {path}: it is a filesystem/home "
            "root or an ancestor of $HOME/cwd")

    if path.exists():
        if not path.is_dir():
            raise ValueError(
                f"refusing to reset pinned artifact dir {path}: it is not a directory")
        non_empty = any(path.iterdir())
        ours = _sentinel_is_ours(path)
        if non_empty and not ours:
            raise ValueError(
                f"refusing to reset {path}: it is non-empty and lacks our "
                f"{ARTIFACT_SENTINEL!r} marker, so it is not an artifact dir this "
                "harness created (it looks like real data). Point --artifact-dir at a "
                "dedicated path, or remove it yourself if you are sure.")
        print(f"  resetting pinned artifact dir (wiping prior contents): {path}",
              flush=True)
        shutil.rmtree(path, ignore_errors=True)
    path.mkdir(parents=True)
    _write_artifact_sentinel(path, "pinned")
    return path


def cleanup_artifact_dir(path: Path, parent: Path, keep: bool = False) -> bool:
    """Remove a per-run artifact dir (incl. its multi-GB system.dsk clone).

    Returns True iff it removed the dir. `keep=True` preserves it — a FAILED run's
    logs/result.json are the evidence for what went wrong, so callers keep on
    failure (and honour `keep_artifacts_requested()`).

    Guarded: refuses any `path` that is not STRICTLY inside `parent` (and refuses
    the parent itself), so a mistaken path can never rmtree an unrelated tree. We
    just recovered from a 487 GB /tmp blowup, so reclaiming the clone matters — but
    never at the cost of deleting the wrong thing.
    """
    path = Path(path).resolve()
    parent = Path(parent).resolve()
    if keep:
        return False
    if parent not in path.parents:
        raise ValueError(
            f"refusing to remove {path}: it is not strictly inside {parent}")
    if not _sentinel_is_ours(path):
        raise ValueError(
            f"refusing to remove {path}: it lacks our regular-file "
            f"{ARTIFACT_SENTINEL!r} ownership marker")
    shutil.rmtree(path, ignore_errors=True)
    return not path.exists()


def prune_orphan_artifact_dirs(parent: Path, max_age_hours: float = 6.0) -> int:
    """Age-based reaper: sweep run dirs under `parent` older than the window.

    Belt-and-suspenders for the on-exit cleanup: a crash or SIGKILL leaves a run
    dir (and its full-size system.dsk clone) behind, and those accumulate silently
    until the volume fills. Only direct children of `parent` are considered, and
    only those whose mtime is older than the window — a live/recent run is never
    touched. Returns the number of dirs removed. Missing parent is a no-op.
    """
    parent = Path(parent)
    if not parent.is_dir():
        return 0
    # Keys on mtime, which a frozen clock could stall — acceptable here: a gate run
    # lives <=900s, far under the 6h window, so a live run is never in reaping range.
    cutoff = time.time() - max_age_hours * 3600.0
    removed = 0
    for child in parent.iterdir():
        try:
            if (child.is_dir() and child.stat().st_mtime < cutoff
                    and _sentinel_is_ours(child)):
                shutil.rmtree(child, ignore_errors=True)
                if not child.exists():
                    removed += 1
        except OSError:
            pass          # racing another run's cleanup is fine; skip it
    return removed
