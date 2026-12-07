#!/usr/bin/env python3
"""#1012 gate: runtime writable volumes and the host-write coherence window.

ONE boot on `heavy-finder`, with an optical disc inserted, exercising in order:

  P1  the install-time volume mounts (#1011's path, unchanged)
  P2  a SECOND volume attaches over RPC *after* the driver is open and mounts
  P3  a DISC is inserted into the running guest through the shipped runtime
      optical path, and the boot disk, the disc and BOTH writable volumes are then
      mounted at the same instant -- the thing no existing path allows
  P4  a host-write round trip through the coherence window, with the GUEST's own
      File Manager confirming it can see the host's file
  P5  the volume passes a STRUCTURAL check afterwards -- not a directory listing
  P6  boundary B1: with a file held open inside Mac OS, the window is REFUSED
      with `refused-busy`; releasing the file and repeating it is the positive
      control that makes the refusal mean something
  P7  the volume detaches and leaves the list
  P8  a REAL `sheep stage` APM image -- the exact shape a Software Library title
      arrives in -- attaches WRITABLE, mounts, the GUEST writes a file to it, and
      that file is still there after a detach and a re-attach
  P9  volume B detach/re-attach CYCLED several times after both its coherence
      window and held-file refusal/release residues.  Every cycle retains DQE,
      VCB, #332-attempt, mount-state, modal, and guest-liveness evidence.

SheepStation's OWN Rust RPC client is exercised by `run_volume_rust_client.py`, on a
boot of its own. It cannot share this one: the emulator accepts exactly ONE client for
the life of the process (`ns_rpc_client_connected` in main_unix.cpp is set on the first
accept and never cleared), so a second connection sits unaccepted in the backlog and
every read returns EAGAIN -- measured here twice before the latch was found, and it
looks exactly like a framing fault while being nothing of the kind.

WHAT THIS GATE IS BUILT AROUND
------------------------------
1. A DIRECTORY LISTING IS NOT A VERIFICATION. The coherence spike measured a
   volume that listed eight plausible files, read them back with err=0, and stood
   at 141 structural violations. P5 uses `hfs_verify.py` -- the spike's own
   checker, REUSED here rather than rebuilt (restored from
   `spike-coherence-THROWAWAY.diff`), with its mutation controls kept as standing
   tests in `tests/test_hfs_verify.py`.
2. `machfs` cannot parse a DAMAGED volume at all (B7), so a host-side read
   failure may mean corruption rather than a bug in this script. Such a failure
   is reported as a product FAILURE with that ambiguity stated, never swallowed.
3. `machfs.Volume().read()` DOES NOT RESTORE THE VOLUME NAME. Every host write
   here carries it across explicitly; the spike's first run silently renamed the
   volume to `Untitled` and invalidated itself.
4. Roughly one boot in three aborts before S2b and produces a plausible but
   meaningless log. `EXC-NK] FATAL` is counted before any result is read.
5. EVERY PHASE HERE DRIVES THE PYTHON RPC CLIENT (`sse2e/volumes.py`), so this file
   measures the emulator's CONTRACT and not the client the packaged app actually
   uses. That is the structure by which #1003 shipped a feature dead in the `.app`
   behind green tests -- its gates invoked `sheep` from the worktree, never the
   artifact a user runs. `run_volume_rust_client.py` closes that gap separately.
6. P1-P7 use FLAT HFS fixtures, which is what #1011 measured. Every writable
   Software Library title is APM-wrapped (`sheep stage` produces `apm-hfsplus-data`),
   and the driver's `find_hfs_partition()` is the only thing that reconciles the
   two. P8 exists because that was inherited rather than measured, and because
   "your saves are still there" is the headline claim of the whole feature: it is
   the one phase where the GUEST does the writing and the file has to survive the
   volume leaving and coming back.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import time
from pathlib import Path
from typing import Callable, TypeVar

import machfs

import hfs_verify
from sse2e.harness_boot import TEST_BOOT_ARG, mark_test_boot  # noqa: E402,F401
from sse2e import (disk, disk_probe, fast_path, hfs_catalog, hle_disk, newworld, observe, rpc,
                   siliconsheep, volumes)

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
from sheeplib import media  # noqa: E402

import run_newworld


HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
SHEEP = HERE.parent / "tools" / "sheep"
PREFS_TEMPLATE = REPO / "SheepShaver/tools/prefs-templates/newworld-hle-disk.prefs"
PROFILE = "heavy-finder"
# #1650's VM-on discriminator is not comparable on the ordinary product disk.
# This committed profile fixes all three arm dimensions: the v02.27 ROM, the
# guest's VM-on/lane-zero configuration, and the Photoshop measurement medium.
# Keeping that selection here prevents a caller from accidentally recreating
# R13's incompatible 9.2.2-disk / VM-on pairing by hand.
UNIT62_VM_ON_PROFILE = "heavy-finder-v0227-vmon"
UNIT62_VM_ON_ASSET = "disk-ata-921-photoshop"
UNIT62_VM_ON_PREFS_TEMPLATE = REPO / "SheepShaver/tools/prefs-templates/visual-park-v0227.prefs"
READY_MARKER = "[READY] desktop settled"
# Not a fixed version string: this profile's default moved 9.2.1 -> 9.2.2 in
# #1000, and pinning one of them makes an unrelated product change fail this
# gate for a reason that has nothing to do with volumes. What matters is that
# the guest reported a Mac OS 9.2.x system at all.
OS_MARKER = re.compile(r"\[SYSV\] osVersion=0x09(?P<minor>[0-9a-f]{2})")

# Stable parent for per-run artifact dirs. Each run gets a UNIQUE dir under this
# root (see --artifact-root), so concurrent slots never collide; the root itself
# is only ever created and swept by the age reaper, never rmtree'd wholesale.
ARTIFACT_ROOT = Path("/tmp/e2e-writable-volumes")
# How long an orphaned run dir (leaked by a crash/kill, incl. its multi-GB
# system.dsk clone) may linger under the root before the reaper sweeps it.
ARTIFACT_MAX_AGE_HOURS = 6.0

VOLUME_A = "NS1012A"        # attached at install time, as #1011 does
VOLUME_B = "NS1012B"        # attached at RUNTIME over RPC -- the new capability
HOST_FILE = "HOSTNEW.txt"
HOST_BODY = b"written by the host through the coherence window\r"
HELD_FILE = "HELD.txt"

# THE DISC, AND WHY IT ARRIVES AT RUNTIME.
#
# The disc is inserted into an ALREADY-BOOTED guest through the shipped runtime
# optical path (#513, `ns_runtime_optical_insert`), which is what the product
# does -- PR #1003's Software Library inserts a staged disc into a running VM.
# The guest therefore boots from the ATA hard disk, and the coexistence claim is
# the real one: boot disk, disc, and two writable HLE volumes, all mounted at the
# same instant.
#
# THREE EARLIER ATTEMPTS, and what each one established:
#   * the bootable 9.2.2 install ISO handed to the ROM at launch: the guest BOOTS
#     FROM THE DISC and the ATA disk never appears in the drive queue. Everything
#     passed, but it measured a weaker claim than the criterion states.
#   * a bare HFS image at launch: the boot never settled -- the guest read the
#     4096-block disc 89 times over (`blocks_read=364748`) hunting a partition map.
#   * the same image wrapped by `apm.wrap_hfs_data_only`, still at launch: the
#     boot never settled either.
# The common factor was LAUNCH, not the fixture: the ROM tries to boot whatever is
# in the drive at startup. Inserting at runtime removes the question entirely.
#
# The disc itself comes from `sheep stage`, the product's own staging pipeline, so
# it is a known-good `apm-hfs-data` disc rather than something hand-rolled here.
DISC_VOLUME = "NS1012CD"
DISC_FILE = "DISCFILE.txt"
# P8: a writable Software Library title, and the file the GUEST writes onto it.
# P9: how many detach/re-attach cycles to sample, and how long a remount may take.
# The measured good case is a few seconds; 90 s is generous enough that a slow guest
# is not counted as a failure.
REATTACH_CYCLES = 4
REATTACH_DEADLINE_S = 90.0
TITLE_VOLUME = "NS1012SW"
GUEST_SAVE_FILE = "SAVEGAME.DAT"
# These generated fixture bytes are invariant, so their staged metadata must be
# invariant too. The stage key intentionally includes whole-second file mtimes
# because MacBinary preserves them; leaving "now" here made identical parallel
# gates build separate native images and delayed the second boot past the first.
FIXTURE_MTIME = 946684800  # 2000-01-01T00:00:00Z, metadata only
# An empty packet drive at device 1 -- the shape `sheep boot --system` gives an
# installed Mac, and what the runtime insert needs, since the emulator refuses to
# insert into a drive that is not empty.
# `sheep boot --system` sets NS_M18_ATAPI_DEVICE=1 itself ("an installed Mac
# normally keeps an empty packet drive at device 1"), which is exactly the drive
# the runtime insert needs, so this gate does not set it a second time.
# A FULL Mac OS 9.2.2 install, booted as a persistent ATA device 0 through
# `sheep boot --system`. This is the same source the proven runtime-optical gate
# (#513, run_siliconsheep_optical.py) builds its VM from.
#
# WHY NOT `heavy-finder`'s own boot volume: it is a minimal 9.2.1 system with no
# driver for the packet device, so a disc inserted at runtime is invisible to it
# -- no drive queue element at any point, 2 TUR + 2 INQUIRY at boot and nothing
# after (see docs/planning/RUNTIME-OPTICAL-DRIVER-LOAD.md). The coexistence
# criterion is a product claim about a real installed Mac, so it is measured on
# one.
#
# ALWAYS CLONED, NEVER USED IN PLACE: `--system` is a persistent writable device
# 0 and the guest's changes land in the file it is given.
DEFAULT_SYSTEM = Path("/Users/Shared/macemu/macos922-import-source.dsk")
# ExtFS stamps DiskRefNum on its own drive-queue element while owning no unit
# table entry (#1010); its volume is not a disc, not ours, and not the boot disk.
EXTFS_REFNUM = -63

# machfs writes variable-length catalog thread records where HFS wants a fixed
# 46 bytes; /sbin/fsck_hfs independently reports the same thing on the same
# fixture. A fixture-writer defect that exists before the experiment starts, so
# it is baselined -- and nothing else is.
VERIFY_FLAGS = dict(baseline_quirks=True, altmdb_geometry_only=True)
T = TypeVar("T")


class GateFailure(RuntimeError):
    """A measured product failure."""


class Inconclusive(RuntimeError):
    """The gate could not measure. NOT a product verdict."""


class Unit62SeamComplete(RuntimeError):
    """A bounded reachability mode is complete; final cleanup still decides it."""


def unit62_terminal_verdict(*, seam_only: bool, ended: str, powerdown: bool,
                            dump_done: bool) -> tuple[str, str | None]:
    """Classify final cleanup after a nominally successful Unit-62 observation."""
    if ended == "guest-shutdown" and powerdown and dump_done:
        return "PASS", None
    if seam_only:
        return "INCONCLUSIVE", "reachability observation did not end in authenticated guest shutdown"
    return "FAIL", "runtime validation did not end in authenticated guest shutdown"


def unit62_data_aperture_receipt(line: str) -> str:
    """Accept only the in-band state/attestation control for R10.

    This proves the coupled gates were evaluated and BAR0 was host-backed; it
    deliberately does not claim that a composite write executed.
    """
    if ("[DATA-TXN-HOST-APERTURE] ARMED" not in line
            or "which is ARMED" not in line
            or "attested=1" not in line
            or re.search(r"\bindex=[0-9]+\b", line) is None):
        raise Inconclusive("host-aperture receipt lacks composite-write ARMED or BAR0 attestation")
    return line


def classify_p9_cycles(cycles: list[dict[str, object]], intended: int) -> str:
    """Return REPRODUCED only for the retained authentic #1014 signature."""
    if any(cycle.get("control_failure") for cycle in cycles):
        return "INCONCLUSIVE"

    required_controls = {"queue_dump", "log_read", "queue_parse", "modal_parse",
                         "mount_list", "guest_ping"}

    def attempts_in(cycle: dict[str, object]) -> list[tuple[int, int]] | None:
        attempts = cycle.get("automount_attempts")
        if not isinstance(attempts, list):
            return None
        parsed = []
        for line in attempts:
            matches = re.findall(r"\battempt=(\d+)/(\d+)\b", str(line))
            if len(matches) != 1:
                return None
            parsed.append((int(matches[0][0]), int(matches[0][1])))
        return parsed

    def complete(cycle: dict[str, object]) -> bool:
        controls = cycle.get("evidence_controls")
        if not isinstance(controls, dict) or not all(
                controls.get(name) is True for name in required_controls):
            return False
        return (isinstance(cycle.get("dqe"), list)
                and isinstance(cycle.get("vcb"), list)
                and isinstance(cycle.get("modal_events"), list)
                and isinstance(cycle.get("mount_state_observed"), str)
                and cycle.get("guest_responsive") is True
                and bool(cycle.get("guest_liveness"))
                and attempts_in(cycle) in (
                    [], [(1, 3)], [(1, 3), (2, 3)],
                    [(1, 3), (2, 3), (3, 3)]))

    if not cycles or any(not complete(cycle) for cycle in cycles):
        return "INCONCLUSIVE"

    if len(cycles) == intended and all(cycle.get("mounted") for cycle in cycles):
        for cycle in cycles:
            drive = cycle.get("target_drive")
            if (not complete(cycle)
                    or cycle.get("mount_state_observed") != "mounted"
                    or bool(cycle.get("modal_events"))
                    or not any(entry.get("drive") == drive
                               and entry.get("in_place", 0) != 0
                               for entry in cycle["dqe"] if isinstance(entry, dict))
                    or not any(entry.get("drive") == drive
                               for entry in cycle["vcb"] if isinstance(entry, dict))):
                return "INCONCLUSIVE"
        return "NOT_REPRODUCED"
    for cycle in cycles:
        drive = cycle.get("target_drive")
        dqe = cycle.get("dqe", [])
        vcb = cycle.get("vcb", [])
        parsed_attempts = attempts_in(cycle)
        if (cycle.get("phase") == "mount"
                and cycle.get("outcome") == "never-mounted"
                and cycle.get("still_installed") is True
                and cycle.get("mount_state") == "not-mounted"
                and cycle.get("mount_state_observed") == "not-mounted"
                and any(entry.get("drive") == drive and entry.get("in_place", 0) != 0
                        for entry in dqe if isinstance(entry, dict))
                and not any(entry.get("drive") == drive
                            for entry in vcb if isinstance(entry, dict))
                and parsed_attempts == [(1, 3), (2, 3), (3, 3)]
                and bool(cycle.get("modal_events"))):
            return "REPRODUCED"
    # Refused detach/attach, RPC loss, incomplete cycles, or an incomplete
    # producer/consumer signature did not measure the historical failure.
    return "INCONCLUSIVE"


def finalize_p9_detach(
        detach: Callable[[], volumes.VolumeStatus],
        cycle_cleanup: dict[str, object] | None,
        expected_path: str, expected_drive: int) -> dict[str, object]:
    """Detach once, or retain the exact successful post-snapshot receipt."""
    canonical_path = str(Path(expected_path).resolve())
    cleanup_path = cycle_cleanup.get("path") if isinstance(cycle_cleanup, dict) else None
    cleanup_canonical_path = (str(Path(cleanup_path).resolve())
                              if isinstance(cleanup_path, str) and cleanup_path else "")
    if (isinstance(cycle_cleanup, dict)
            and cycle_cleanup.get("operation") == "detach"
            and cycle_cleanup.get("ok") is True
            and cycle_cleanup.get("outcome") == volumes.OUTCOME_OK
            and cleanup_canonical_path == canonical_path
            and cycle_cleanup.get("canonical_path") == cleanup_canonical_path
            and cycle_cleanup.get("drive") == expected_drive):
        # The RPC receipt must identify the same canonical path and drive. A
        # pathless or cross-target success cannot prove fixture B was detached;
        # reusing it would skip the real cleanup and forge a terminal state.
        return {
            "operation": "detach", "ok": True,
            "outcome": cycle_cleanup.get("outcome"),
            "path": cycle_cleanup.get("path"),
            "canonical_path": cleanup_canonical_path,
            "drive": cycle_cleanup.get("drive"),
            "source": "cycle-post-snapshot-cleanup",
            "destructive_call": False,
            "receipt": cycle_cleanup.get("receipt"),
        }

    final = detach()
    final_canonical_path = str(Path(final.path).resolve()) if final.path else ""
    identity_match = (final_canonical_path == canonical_path
                      and final.drive == expected_drive)
    return {
        "operation": "detach", "ok": final.ok and identity_match,
        "rpc_ok": final.ok, "outcome": final.outcome,
        "path": final.path, "canonical_path": final_canonical_path,
        "drive": final.drive, "identity_match": identity_match,
        "source": "phase-final-cleanup", "destructive_call": True,
        "receipt": final.describe(),
    }


def finish_p9_phase(
        phase: dict[str, object], final_detach: dict[str, object],
        reproduction_verdict: str) -> None:
    """Persist terminal cleanup, then deliver P9's measured three-way verdict."""
    phase["final_detach"] = final_detach
    if final_detach.get("ok") is not True:
        phase["failure_reproduced"] = False
        phase["reproduction_verdict"] = "INCONCLUSIVE"
        raise Inconclusive(f"P9 final detach control failed: {final_detach}")
    if reproduction_verdict == "INCONCLUSIVE":
        raise Inconclusive("P9 did not complete or retain the authentic #1014 signature")
    if reproduction_verdict == "REPRODUCED":
        raise GateFailure("P9 retained the authentic #1014 no-VCB/exhausted/modal signature")


def log(message: str) -> None:
    print(message, flush=True)


def p8_result_record(*, drive: int, volume_name: str, guest_write: str,
                     survived_detach_reattach: str) -> dict[str, object]:
    """Serializable P8 evidence, with no HFS-Standard-only catalog claim."""
    return {
        "shape": "apm-hfsplus-data",
        "drive": drive,
        "volume_name": volume_name,
        "guest_write": guest_write,
        "survived_detach_reattach": survived_detach_reattach,
        "cache_byte_identical": True,
    }


# --------------------------------------------------------------------------- fixtures


def build_fixture(path: Path, name: str, size_mb: int = 16) -> None:
    volume = machfs.Volume()
    volume.name = name
    readme = machfs.File()
    readme.data = f"NewSheep #1012 fixture {name}\r".encode("mac_roman")
    readme.type = b"TEXT"
    readme.creator = b"ttxt"
    volume["README.txt"] = readme
    path.write_bytes(volume.write(size_mb * 1024 * 1024, align=512,
                                  desktopdb=False, bootable=False))


def verify_structure(path: Path, tag: str) -> dict[str, object]:
    """Structural verdict on an image, with `unreadable` kept distinct from dirty."""
    report = hfs_verify.verify(str(path), **VERIFY_FLAGS)
    log(f"  hfs_verify {tag}: ok={report.ok} unreadable={report.unreadable} "
        f"violations={len(report.violations)}")
    for line in report.violations[:8]:
        log(f"    {line}")
    return report.to_json()


def verifier_positive_control(fixture: Path, work: Path) -> dict[str, object]:
    """The checker must FIRE on a mutation, or a clean verdict proves nothing."""
    import struct

    mutated = work / "verifier-control.img"
    data = bytearray(fixture.read_bytes())
    struct.pack_into(">H", data, 1024 + 34, 1)          # drFreeBks
    mutated.write_bytes(bytes(data))
    report = hfs_verify.verify(str(mutated), **VERIFY_FLAGS)
    codes = sorted({line.split(":", 1)[0] for line in report.violations})
    log(f"  verifier control on a mutated copy: ok={report.ok} codes={codes}")
    if report.ok:
        raise Inconclusive(
            "the structural checker did not fire on a deliberately corrupted copy of "
            "this very fixture; a CLEAN verdict later would prove nothing")
    mutated.unlink()
    return {"fired": True, "codes": codes}


def host_add_file(image: Path, volume_name: str, filename: str, body: bytes) -> None:
    """Add one file to a volume from the HOST, preserving the volume name.

    `machfs.Volume().read()` does not restore the name; the coherence spike's
    first run silently renamed every volume it touched to `Untitled`.
    """
    size = image.stat().st_size
    volume = machfs.Volume()
    try:
        volume.read(image.read_bytes())
    except Exception as exc:                             # noqa: BLE001
        raise GateFailure(
            f"the host could not parse {image.name} to write to it ({exc!r}). "
            "machfs cannot parse a DAMAGED volume at all (boundary B7), so this may "
            "be corruption rather than a fault in this script") from exc
    volume.name = volume_name                            # instrument bug, see docstring
    entry = machfs.File()
    entry.data = body
    entry.type = b"TEXT"
    entry.creator = b"ttxt"
    volume[filename] = entry
    image.write_bytes(volume.write(size, align=512, desktopdb=False, bootable=False))


def optical_volume_name(iso: Path) -> str:
    """The staged disc's bounded APM/HFS identity, for guest coexistence checks."""
    try:
        info = media.inspect(iso)
    except media.MediaError as exc:
        raise Inconclusive(f"{iso} has no HFS volume this gate can name: {exc}") from exc
    if not info.is_data_volume:
        raise Inconclusive(f"{iso} is {info.kind}, not a staged HFS data volume")
    return info.volume


def volume_names_now(probe: "disk_probe.GuestProbe", run_dir: Path, tag: str) -> set[str]:
    """Names in the guest's VCB queue at one instant, via the driver's own walk.

    Each call uses its OWN tag: `hle_disk.parse` accumulates by tag, so reusing
    one would merge an earlier snapshot into a later one and report volumes as
    simultaneous that never were.
    """
    probe.dump_queues(tag)
    time.sleep(1.0)             # let the dump reach the log file before reading it
    report = hle_disk.parse((run_dir / "boot.log").read_text(errors="replace"))
    return {v.name for v in report.volumes.get(tag, ())}


def clone_system_disk(source: Path, work: Path) -> Path:
    """APFS-clone the installed system so the run cannot mutate the asset."""
    if not source.is_file():
        raise Inconclusive(
            f"no installed 9.2.2 system at {source}; the coexistence criterion needs a "
            "real install, because a minimal boot volume has no driver for the packet "
            "device (set --system-disk or NS_E2E_NEWWORLD_IMPORT)")
    clone = work / "system.dsk"
    completed = subprocess.run(["cp", "-c", str(source), str(clone)],
                               capture_output=True, text=True, check=False)
    if completed.returncode != 0:        # not APFS, or clonefile refused
        shutil.copy2(source, clone)
    log(f"  system disk cloned: {source.name} -> {clone} "
        f"({clone.stat().st_size // (1024 * 1024)} MB)")
    return clone


def stage_disc(work: Path, cache_dir: Path | None = None) -> Path:
    """Build the data disc with `sheep stage` -- the product's own pipeline.

    Deliberately not hand-rolled: two hand-built discs failed earlier, and the
    staging pipeline already produces exactly the `apm-hfsplus-data` shape the
    Software Library inserts. `sheep stage --json` prints ONE JSON object on
    stdout and nothing else (#1003 -- progress output ahead of it broke every
    consumer), so it is parsed rather than scraped.
    """
    source = work / "disc-src"
    source.mkdir(parents=True, exist_ok=True)
    fixture = source / DISC_FILE
    fixture.write_text("NewSheep #1012 data disc, inserted at runtime.\n")
    os.utime(fixture, (FIXTURE_MTIME, FIXTURE_MTIME))
    command = [str(SHEEP), "stage", str(source), "--volume-name", DISC_VOLUME, "--json"]
    if cache_dir is not None:
        command.extend(["--cache-dir", str(cache_dir)])
    completed = subprocess.run(
        command,
        cwd=REPO, capture_output=True, text=True, check=False)
    if completed.returncode != 0:
        raise Inconclusive(f"`sheep stage` failed ({completed.returncode}): "
                           f"{completed.stderr.strip()}")
    try:
        staged = json.loads(completed.stdout.strip().splitlines()[-1])
    except (ValueError, IndexError) as exc:
        raise Inconclusive(f"`sheep stage --json` did not print JSON: "
                           f"{completed.stdout!r}") from exc
    path = Path(staged["path"])
    if staged.get("kind") != "apm-hfsplus-data":
        raise Inconclusive(f"`sheep stage` produced kind={staged.get('kind')!r}, "
                           "not the data disc this gate inserts")
    if path.stat().st_size % 2048:
        raise Inconclusive(f"staged disc is {path.stat().st_size} bytes, not whole "
                           "2048-byte sectors; the emulator will refuse it")
    log(f"  staged disc: {path} ({staged['volume']}, {staged['kind']}, "
        f"{'cached' if staged.get('cached') else 'built'})")
    return path


def stage_writable_title(work: Path, cache_dir: Path | None = None) -> tuple[Path, Path, str]:
    """Build an APM image the way a writable Library title arrives, and COPY it.

    Two things are being reproduced faithfully rather than approximated. The SHAPE:
    `sheep stage` wraps its HFS volume in an Apple Partition Map, so a Library title
    is never the flat image P1-P7 use. And COPY-ON-ATTACH: SheepStation never hands
    the content-addressed cache file to the guest, because the guest writes through
    to whatever image it is given -- so this attaches a copy, exactly as the product
    does, and the cache file's digest is checked afterwards.
    """
    source = work / "title-src"
    source.mkdir(parents=True, exist_ok=True)
    fixture = source / "About This Title"
    fixture.write_text(
        "NewSheep #1012: a Software Library title, mounted writable.\n")
    os.utime(fixture, (FIXTURE_MTIME, FIXTURE_MTIME))
    command = [str(SHEEP), "stage", str(source), "--volume-name", TITLE_VOLUME, "--json"]
    if cache_dir is not None:
        command.extend(["--cache-dir", str(cache_dir)])
    completed = subprocess.run(
        command,
        cwd=REPO, capture_output=True, text=True, check=False)
    if completed.returncode != 0:
        raise Inconclusive(f"`sheep stage` failed for the title fixture "
                           f"({completed.returncode}): {completed.stderr.strip()}")
    try:
        staged = json.loads(completed.stdout.strip().splitlines()[-1])
    except (ValueError, IndexError) as exc:
        raise Inconclusive("`sheep stage --json` did not print JSON for the title "
                           f"fixture: {completed.stdout!r}") from exc
    cache = Path(staged["path"])
    if staged.get("kind") != "apm-hfsplus-data":
        raise Inconclusive(f"the title fixture staged as kind={staged.get('kind')!r}, "
                           "so this phase would not be measuring the APM shape at all")
    working = work / "title-working-copy.dsk"
    shutil.copy2(cache, working)
    digest = hashlib.sha256(cache.read_bytes()).hexdigest()
    log(f"  staged writable title: {cache.name} ({staged['volume']}, {staged['kind']}, "
        f"{'cached' if staged.get('cached') else 'built'}) "
        f"-> working copy {working.name}")
    return working, cache, digest


def cache_digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


# --------------------------------------------------------------------------- the run


def emulator_pid(run_dir: Path) -> int | None:
    """PID of THIS run's emulator, from its own slot lease. Never `pgrep -f`,
    which matches itself and other agents' instances."""
    lease = newworld.key_value_file(run_dir.parents[1] / "lease")
    value = lease.get("emu_pid", "")
    return int(value) if value.isdigit() else None


def stop_run(proc: subprocess.Popen[str], run_dir: Path | None) -> str:
    outcome = "wrapper-terminated"
    pid = emulator_pid(run_dir) if run_dir is not None else None
    if pid is not None:
        try:
            os.kill(pid, signal.SIGUSR1)        # ask the guest to shut down cleanly
            outcome = "guest-shutdown"
        except ProcessLookupError:
            outcome = "already-exited"
        try:
            # Longer than #1011's 90 s: this run has a 600 MB disc mounted as
            # well as our volumes, and a first run ended "timed-out" at 90 s.
            # The distinction matters -- slow is not hung - so it is measured
            # with room rather than assumed either way.
            proc.wait(timeout=180.0)
            return outcome
        except subprocess.TimeoutExpired:
            outcome = "guest-shutdown-timed-out"
    if proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=30.0)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=10.0)
    if proc.stdout is not None:
        proc.stdout.close()
    return outcome


def wait_for_mount(client: rpc.RpcClient, path: str, deadline_s: float) -> volumes.VolumeEntry:
    """Poll the emulator's own report until the GUEST's VCB exists.

    Never reports a volume as mounted on the strength of having attached it; and
    `cannot-measure` is surfaced rather than counted as "not yet".
    """
    deadline = time.monotonic() + deadline_s
    last = None
    while time.monotonic() < deadline:
        entry = volumes.volume_list(client).by_path(path)
        if entry is not None:
            last = entry
            if entry.mounted:
                return entry
            if entry.mount_state == "cannot-measure":
                raise Inconclusive(
                    f"the VCB queue could not be read while waiting for {path}; "
                    "this is not a measured 'not mounted'")
        time.sleep(1.0)
    raise GateFailure(
        f"{path} never gained a VCB within {deadline_s:.0f}s (last seen: {last})")


def unit62_runtime_receipt(listing: volumes.VolumeList, path: str, drive: int,
                           *, mounted: bool) -> dict[str, object]:
    """Fail closed on duplicate or unobservable runtime-attach state.

    This deliberately uses the driver's `list` contract rather than treating an
    attach reply as a mount.  A returned `ok` only says the host accepted a
    request; exactly one matching, mounted entry is the minimum receipt that the
    guest-facing mount survived it.  Conversely, after detach *zero* entries is
    required: a stale DQE must not be reported as an empty success.
    """
    matches = [entry for entry in listing.volumes if entry.path == path]
    if len(matches) != (1 if mounted else 0):
        raise GateFailure(
            f"runtime volume list has {len(matches)} entries for {path}, expected "
            f"{1 if mounted else 0}; duplicate/stale runtime state is not safe")
    if not mounted:
        return {"path": path, "entries": 0}
    entry = matches[0]
    if (not listing.driver_open or not entry.installed or not entry.mounted
            or entry.mount_state != "mounted" or entry.drive != drive):
        raise GateFailure(
            f"runtime attach lacks one installed mounted entry on drive {drive}: {entry}")
    return {"path": path, "entries": 1, "drive": entry.drive,
            "mounted": entry.mounted, "mount_state": entry.mount_state,
            "installed": entry.installed, "volume_name": entry.volume_name}


def unit62_queue_receipt(probe: disk_probe.GuestProbe, boot_log: Path, tag: str,
                         drive: int, *, present: bool) -> dict[str, object]:
    """Require the guest's DQE and VCB walks to agree with the RPC list."""
    reply = probe.dump_queues(tag, timeout=60.0)
    if reply.cannot_measure:
        raise Inconclusive(f"queue probe {tag} cannot measure: {reply.body}")
    time.sleep(1.0)  # the ack is emitted before its stderr dump reaches boot.log
    report = hle_disk.parse(boot_log.read_text(errors="replace"))
    dqe = [entry for entry in report.drives.get(tag, ())
           if entry.drive == drive and entry.refnum == -63]
    vcb = [entry for entry in report.volumes.get(tag, ())
           if entry.drive == drive and entry.refnum == -63]
    if present and (len(dqe) != 1 or len(vcb) != 1 or dqe[0].in_place == 0):
        raise GateFailure(f"{tag} lacks one in-place Unit-62 DQE and VCB: dqe={dqe} vcb={vcb}")
    if not present and (dqe or vcb):
        raise GateFailure(f"{tag} retains Unit-62 DQE/VCB after detach: dqe={dqe} vcb={vcb}")
    return {"tag": tag, "probe": reply.body,
            "dqe": [entry.__dict__ for entry in dqe],
            "vcb": [entry.__dict__ for entry in vcb]}


def unit62_extfs_queue_receipt(probe: disk_probe.GuestProbe, boot_log: Path,
                               tag: str) -> dict[str, object]:
    """The original ExtFS DQE/VCB must survive every #1012 operation unchanged."""
    reply = probe.dump_queues(tag, timeout=60.0)
    if reply.cannot_measure:
        raise Inconclusive(f"queue probe {tag} cannot measure: {reply.body}")
    time.sleep(1.0)
    report = hle_disk.parse(boot_log.read_text(errors="replace"))
    dqe = [entry for entry in report.drives.get(tag, ())
           if entry.drive == 1 and entry.refnum == -63]
    vcb = [entry for entry in report.volumes.get(tag, ())
           if entry.drive == 1 and entry.refnum == -63]
    if len(dqe) != 1 or len(vcb) != 1 or dqe[0].in_place == 0:
        raise GateFailure(f"{tag} lost/duplicated ExtFS drive 1: dqe={dqe} vcb={vcb}")
    return {"tag": tag, "probe": reply.body,
            "dqe": [entry.__dict__ for entry in dqe],
            "vcb": [entry.__dict__ for entry in vcb]}


def unit62_extfs_write_receipt(probe: disk_probe.GuestProbe, root: Path, name: str,
                               payload: bytes) -> dict[str, object]:
    """Require guest File Manager I/O *and* the resulting ExtFS host bytes."""
    reply = probe.write_file(1, name, payload, timeout=60.0)
    if reply.cannot_measure:
        raise Inconclusive(f"guest ExtFS write could not be measured: {reply.body}")
    fields = {key: reply.field(key) for key in
              ("create_err", "open_err", "write_err", "close_err", "wrote", "expected")}
    if any(fields[key] != "0" for key in
           ("create_err", "open_err", "write_err", "close_err")):
        raise GateFailure(f"guest ExtFS write failed: {reply.body}")
    if fields["wrote"] != str(len(payload)) or fields["expected"] != str(len(payload)):
        raise GateFailure(f"guest ExtFS wrote wrong byte count: {reply.body}")
    path = root / name
    try:
        host_bytes = path.read_bytes()
    except OSError as exc:
        raise GateFailure(f"guest ExtFS write produced no host file {path}: {exc}") from exc
    if host_bytes != payload:
        raise GateFailure(f"guest ExtFS write host bytes differ for {path}")
    return {"guest": reply.body, "path": str(path), "bytes": len(host_bytes)}


def unit62_lease_receipt(run_dir: Path) -> dict[str, object]:
    """Bind the experiment to the live slot lease, not a path printed by another run."""
    lease = newworld.key_value_file(run_dir.parents[1] / "lease")
    pid_text, wrapper_text, started, leased_dir = (lease.get("emu_pid", ""),
                                                   lease.get("wrapper_pid", ""),
                                                   lease.get("start", ""),
                                                   lease.get("rundir", ""))
    if (not pid_text.isdigit() or not wrapper_text.isdigit() or not started.isdigit()
            or not leased_dir):
        raise Inconclusive(f"slot lease lacks numeric emu_pid/wrapper_pid/start/rundir: {lease}")
    if Path(leased_dir).resolve() != run_dir.resolve():
        raise Inconclusive(f"slot lease rundir is not this run: {leased_dir!r} != {run_dir}")
    try:
        os.kill(int(pid_text), 0)
        os.kill(int(wrapper_text), 0)
    except OSError as exc:
        raise Inconclusive(f"leased emulator/wrapper is not live: {exc}") from exc
    return {"emu_pid": int(pid_text), "wrapper_pid": int(wrapper_text),
            "started": started, "rundir": str(run_dir.resolve())}


def wait_for_unit62_lease(run_dir: Path, *, timeout_s: float = 10.0,
                          poll_s: float = 0.1,
                          monotonic: Callable[[], float] = time.monotonic,
                          sleep: Callable[[float], None] = time.sleep) -> dict[str, object]:
    """Wait out the wrapper's bounded lease-publication window.

    `wait_for_launch()` observes the wrapper's run directory before the wrapper
    records the child PID.  That partial lease is expected but cannot identify a
    guest run; do not use it until all identity fields are present and live.
    """
    deadline = monotonic() + timeout_s
    last_error = "lease was never read"
    while True:
        try:
            return unit62_lease_receipt(run_dir)
        except Inconclusive as exc:
            last_error = str(exc)
        if monotonic() >= deadline:
            raise Inconclusive(
                f"slot lease did not publish numeric emu_pid/start/rundir within "
                f"{timeout_s:.1f}s ({last_error})")
        sleep(poll_s)


def unit62_marker_after(text: str, marker: str, offset: int) -> bool:
    """A receipt must be appended after its preceding seam receipt."""
    return text.find(marker, offset) >= 0


def stop_unit62_run(proc: subprocess.Popen[str], run_dir: Path | None,
                    accepted_lease: object) -> str:
    """Clean up Unit-62 validation without trusting a partial/reused slot lease.

    The generic gate predates exact lease identity and may signal any numeric
    `emu_pid`.  This mode's failure path often has exactly that partial lease,
    so it revalidates the accepted PID/start/rundir tuple immediately before
    signaling.  If identity is absent or changed, it terminates only its wrapper.
    """
    accepted = accepted_lease if isinstance(accepted_lease, dict) else {}
    outcome = "cleanup-identity-unverified"
    verified = False
    if run_dir is not None:
        # A terminal lease is historic evidence, not a handle for a current
        # process. In particular, PID reuse after `exit_status=134` must never
        # receive a signal merely because the old tuple still matches.
        raw = newworld.key_value_file(run_dir.parents[1] / "lease")
        if not raw.get("exit_status") and not raw.get("end"):
            try:
                current = unit62_lease_receipt(run_dir)
                verified = (current.get("emu_pid") == accepted.get("emu_pid")
                            and current.get("wrapper_pid") == accepted.get("wrapper_pid")
                            and current.get("started") == accepted.get("started")
                            and current.get("rundir") == accepted.get("rundir")
                            and current.get("rundir") == str(run_dir.resolve()))
            except Inconclusive:
                verified = False
    if verified:
        try:
            os.kill(int(accepted["emu_pid"]), signal.SIGUSR1)
            outcome = "guest-shutdown"
        except ProcessLookupError:
            outcome = "already-exited"
        try:
            proc.wait(timeout=30.0)
            return outcome
        except subprocess.TimeoutExpired:
            outcome = "guest-shutdown-timed-out"
            # The emulator is still owned by this exact lease, but the `sheep`
            # parent can already have detached from its slot wrapper.  Terminate
            # that *same recorded wrapper* before falling back to the launcher
            # process below.  Otherwise a failed seam can leave a live wrapper
            # holding the machine-wide lease after its guest has exited.
            try:
                # Revalidate after the wait: a dead wrapper PID can be reused.
                current = unit62_lease_receipt(run_dir)
                same = all(current.get(key) == accepted.get(key)
                           for key in ("emu_pid", "wrapper_pid", "started", "rundir"))
                if not same:
                    raise Inconclusive("wrapper lease changed during guest shutdown wait")
                os.kill(int(accepted["wrapper_pid"]), signal.SIGTERM)
                outcome = "wrapper-terminated-after-guest-shutdown-timeout"
            except (Inconclusive, KeyError, TypeError, ValueError, ProcessLookupError):
                # An absent/dead wrapper is not a licence to signal a PID found
                # elsewhere; the generic launcher fallback remains our only
                # owned cleanup handle in that case.
                pass
            try:
                proc.wait(timeout=30.0)
                return outcome
            except subprocess.TimeoutExpired:
                pass
    if proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=30.0)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=10.0)
    if proc.stdout is not None:
        proc.stdout.close()
    return outcome


def unit62_census_receipt(log_text: str) -> dict[str, object]:
    """Return the complete exit census, refusing a truncated/overflowed observation."""
    summary = re.findall(r"\[EXTFS-UNIT62\] census: total=(\d+) rows=(\d+) overflow=(\d+) "
                         r"watch_drive=(-?\d+) prime_to_watch_drive=(\d+) "
                         r"control_to_watch_drive=(\d+) status_to_watch_drive=(\d+)", log_text)
    rows = [line for line in log_text.splitlines()
            if line.startswith("[EXTFS-UNIT62] census row ")]
    if len(summary) != 1:
        raise Inconclusive(f"expected one Unit-62 exit census, saw {len(summary)}")
    total, used, overflow, watch, prime, control, status = map(int, summary[0])
    if watch != 1 or overflow != 0 or len(rows) != used:
        raise Inconclusive(f"Unit-62 census incomplete: rows={len(rows)}/{used} overflow={overflow}")
    if prime != 0 or control != 0 or status != 0:
        raise Inconclusive("Unit-62 census saw drive-1 Prime/Control/Status; its safety impact "
                           "is not established by this runtime discriminator")
    return {"total": total, "rows": used, "overflow": overflow, "watch_drive": watch,
            "prime_to_watch_drive": prime, "control_to_watch_drive": control,
            "status_to_watch_drive": status, "row_receipts": rows}


def unit62_runtime_arm_env(args: argparse.Namespace) -> list[str]:
    """Return explicit emulator variables for the narrow Unit-62 arm.

    The optional lane-zero arm selects the committed canonical VM-on profile in
    ``unit62_runtime_boot_config()``. It never relaxes vector custody and does
    not make a default-on claim for configurations where that lane remains
    active.
    """
    # The control keeps the independent ExtFS probe but pins the Unit-62 install
    # gate to 0.  NS_EXTFS_DISK_UNIT62 is a graduated NewWorld-default selector
    # (#1858), so omitting it would now arm the install: absence is not an off
    # arm (docs/newworld-boot/GRADUATED-SELECTORS.md).
    # UI-auth is a diagnostic only: it records an actual System Error transition
    # if this bounded arm dies before Finder.  It neither changes the Unit-62
    # predicate nor supplies a zero when no snapshot can be taken.  Since #2249 it
    # needs no selector census, which is left out: the census also arms a JIT chain
    # break at the bridge, perturbing dispatch in an arm that only wants $AF0.
    arm_env = ["NS_EXTFS_DISK_UNIT62_PROBE=1", "NS_UI_AUTH=1"]
    arm_env.insert(0, "NS_EXTFS_DISK_UNIT62=0" if args.unit62_runtime_control
                   else "NS_EXTFS_DISK_UNIT62=1")
    if args.unit62_data_aperture:
        # These are a coupled pre-Finder condition: composite writes are inert
        # without the parent transaction gate. Keep the pair explicit so an
        # R10 reachability arm cannot accidentally test only the no-op half.
        arm_env += ["NS_M18_DATA_TXN_HOST_APERTURE=1",
                    "NS_M18_COMPOSITE_APERTURE_WRITES=1"]
    return arm_env


def unit62_runtime_boot_config(args: argparse.Namespace) -> tuple[str, Path]:
    """Return the reviewed profile and private source for a Unit-62 boot.

    The normal #1012 gate deliberately uses the installed 9.2.2 product disk.
    #1650's VM-on arm is different: its historical controls and its known-good
    Finder result use v02.27 plus the Photoshop medium.  A caller-supplied
    system disk would silently turn the run into a new, incomparable arm, so
    fail closed rather than accepting it as a harmless runner convenience.
    """
    if not args.unit62_vmon_lane_zero:
        return PROFILE, args.system_disk
    if args.system_disk != DEFAULT_SYSTEM:
        raise Inconclusive(
            "--unit62-vmon-lane-zero uses the canonical Photoshop medium; "
            "--system-disk would create an unregistered VM-on arm")
    source = run_newworld.resolve_asset(UNIT62_VM_ON_ASSET)
    if source is None or not source.is_file():
        raise Inconclusive(
            f"canonical VM-on medium {UNIT62_VM_ON_ASSET!r} is unavailable")
    return UNIT62_VM_ON_PROFILE, source


def unit62_runtime_prefs_text(args: argparse.Namespace, extfs_root: Path) -> str:
    """Render a Unit-62 prefs file without replacing the selected arm's baseline.

    The ordinary writable-volume gate needs its HLE template.  The VM-on arm
    instead starts from the canonical profile's prefs: substituting the HLE
    template adds the installer CD where this arm deliberately sets `nocdrom`,
    and R14 proved that change alone reaches the startup-disk System Error
    before any Unit-62 or aperture observation.  ExtFS is the only required
    runner addition, so append just that line to the reviewed canonical prefs.
    """
    if args.unit62_vmon_lane_zero:
        return UNIT62_VM_ON_PREFS_TEMPLATE.read_text() + f"extfs {extfs_root}\n"
    return PREFS_TEMPLATE.read_text().replace("{extfs_root}", str(extfs_root))


def run_unit62_runtime(args: argparse.Namespace, artifact_dir: Path) -> int:
    """Exercise #1650's no-initial-backend path against #1012 RPC at runtime.

    The mode is intentionally separate from the broad #1012 product gate.  It
    launches with only `NS_EXTFS_DISK_UNIT62=1`: no `NS_M18_DISK_CLASSIC` and no
    initial image are supplied.  Thus a passing receipt establishes the narrow
    #1012 compatibility discriminator, not a default-on verdict: the separately
    # registered normal C/T/C/T measurement remains required for promotion.
    """
    control = args.unit62_runtime_control
    result: dict[str, object] = {"schema_version": 1,
                                 "mode": ("unit62-runtime-control" if control
                                          else "unit62-runtime"),
                                 "verdict": "INCONCLUSIVE", "initial_backend": "none"}
    proc: subprocess.Popen[str] | None = None
    run_dir: Path | None = None
    boot_started: float | None = None
    code = 4
    try:
        if not args.binary.exists():
            raise Inconclusive(f"no emulator binary at {args.binary}; run `make build`")
        fixture = artifact_dir / "unit62-runtime.img"
        build_fixture(fixture, "NS1650RT")
        extfs_root = artifact_dir / "shared"
        extfs_root.mkdir()
        prefs = artifact_dir / "unit62-runtime.prefs"
        prefs.write_text(unit62_runtime_prefs_text(args, extfs_root))
        profile, source_disk = unit62_runtime_boot_config(args)
        system_disk = clone_system_disk(source_disk, artifact_dir)
        cmd = [str(SHEEP), "boot", "--profile", profile, "--timeout", str(args.timeout),
               "--system", str(system_disk)]
        for arm_env in unit62_runtime_arm_env(args):
            cmd += ["--env", arm_env]
        cmd += ["--env", f"NS_M18_DISK_VOLUME_PROBE_DIR={artifact_dir / 'probe'}",
                "--", "--exclusive", "--prefs", str(prefs),
                "--label", "i1650-unit62-runtime"]
        cmd = mark_test_boot(cmd)
        env = {**os.environ, "NS_SLOT_BINARY": str(args.binary)}
        # An ambient classic arm/image would invalidate the experiment.  Removing
        # both here makes the run identity explicit even when the caller's shell
        # has leftovers from another diagnostic.
        for key in ("NS_M18_DISK_CLASSIC", "NS_M18_DISK_CLASSIC_IMAGE",
                    "NS_EXTFS_DISK_UNIT62", "NS_EXTFS_DISK_UNIT62_PROBE"):
            env.pop(key, None)
        probe = disk_probe.GuestProbe(artifact_dir / "probe")
        probe.dir.mkdir(parents=True, exist_ok=True)
        driver_start = int(time.time())
        result["driver_start"] = driver_start
        log(f"[unit62-runtime boot] {' '.join(cmd)}")
        boot_started = time.monotonic()
        proc = subprocess.Popen(cmd, cwd=REPO, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True, bufsize=1, env=env)
        reader = run_newworld.OutputReader(proc)
        boot_log = run_newworld.wait_for_launch(reader, proc, timeout=90.0)
        if boot_log is None:
            raise Inconclusive("the slot wrapper never published a boot log")
        run_dir = boot_log.parent
        result["run_dir"] = str(run_dir)
        result["lease"] = wait_for_unit62_lease(run_dir)
        if int(result["lease"]["started"]) < driver_start:
            raise Inconclusive("slot lease start predates this emulator launch")
        shutil.copy2(run_dir.parents[1] / "lease", artifact_dir / "lease.raw")
        text, ready = run_newworld.wait_for_text(
            boot_log, READY_MARKER, args.unit62_ready_timeout, proc)
        if ready is None:
            raise Inconclusive("boot never reached a settled Finder before the "
                               f"{args.unit62_ready_timeout}s readiness observation ended")
        result["ready"] = {"marker": READY_MARKER,
                           "wait_cap_s": args.unit62_ready_timeout,
                           "elapsed_s": round(time.monotonic() - boot_started, 3)}
        after_ready = text.find(READY_MARKER) + len(READY_MARKER)
        if args.unit62_data_aperture:
            # This is an in-band receipt, not a launch-time arming banner:
            # host_aperture_gate_on() prints it only when the first canonical
            # transaction reaches an aperture endpoint.  R15 showed that a
            # pre-Finder 120 s wait kills a VM-on boot before its known-good
            # Finder window, so require readiness first and then observe the
            # actual aperture lane.  A missing post-Finder receipt remains
            # inconclusive; moving the wait does not turn silence into a pass.
            text, aperture = run_newworld.wait_for_text(
                boot_log, "[DATA-TXN-HOST-APERTURE] ARMED", 120.0, proc)
            if aperture is None:
                raise Inconclusive("host-aperture arm did not publish its ARMED receipt")
            if not unit62_marker_after(text, "[DATA-TXN-HOST-APERTURE] ARMED", after_ready):
                raise Inconclusive("host-aperture receipt predates Finder readiness")
            after_aperture = (text.find("[DATA-TXN-HOST-APERTURE] ARMED", after_ready)
                              + len("[DATA-TXN-HOST-APERTURE] ARMED"))
            arm_line = next((line for line in text[after_ready:].splitlines()
                             if "[DATA-TXN-HOST-APERTURE] ARMED" in line), "")
            result["data_aperture"] = {"armed_receipt": unit62_data_aperture_receipt(arm_line),
                                       "elapsed_s": round(time.monotonic() - boot_started, 3)}
        expected_arm = "fix=0 probe=1" if control else "fix=1 probe=1"
        text, armed = run_newworld.wait_for_text(
            boot_log, f"[EXTFS-UNIT62] ARMED {expected_arm}", 120.0, proc)
        if armed is None:
            raise Inconclusive(f"ExtFS arm receipt ({expected_arm}) was not observed")
        if not unit62_marker_after(text, f"[EXTFS-UNIT62] ARMED {expected_arm}", after_ready):
            raise Inconclusive("ExtFS arm receipt predates Finder readiness")
        after_extfs_arm = (text.find(f"[EXTFS-UNIT62] ARMED {expected_arm}",
                                     after_aperture if args.unit62_data_aperture else after_ready)
                           + len(f"[EXTFS-UNIT62] ARMED {expected_arm}"))
        if args.unit62_data_aperture and after_extfs_arm <= after_aperture:
            raise Inconclusive("ExtFS arm receipt predates host-aperture receipt")
        expected_probe = "unit62-fix-off" if control else "unit62-fix-on"
        text, extfs_probe = run_newworld.wait_for_text(
            boot_log, f"[DISK-CLASSIC-EXTFS] {expected_probe}: PASS", 120.0, proc)
        if extfs_probe is None:
            raise Inconclusive(f"ExtFS probe {expected_probe} did not report PASS")
        if not unit62_marker_after(text, f"[DISK-CLASSIC-EXTFS] {expected_probe}: PASS", after_ready):
            raise Inconclusive("ExtFS probe receipt predates Finder readiness")
        if text.find(f"[DISK-CLASSIC-EXTFS] {expected_probe}: PASS", after_extfs_arm) < 0:
            raise Inconclusive("ExtFS probe receipt predates ExtFS arm receipt")
        result["extfs_probe"] = {"tag": expected_probe,
                                 "elapsed_s": round(time.monotonic() - boot_started, 3)}
        if control:
            result["verdict"] = "PASS"
            code = 0
            raise Unit62SeamComplete()
        text, decision = run_newworld.wait_for_text(
            boot_log, "[EXTFS-UNIT62] decision=INSTALL", 120.0, proc)
        if decision is None:
            raise GateFailure("Unit-62 never reported decision=INSTALL")
        text, installed = run_newworld.wait_for_text(
            boot_log, "[EXTFS-UNIT62] INSTALLED", 120.0, proc)
        if installed is None:
            raise GateFailure("Unit-62 reported INSTALL but no installed DCE receipt")
        install_lines = [line for line in text.splitlines()
                         if "[EXTFS-UNIT62]" in line and
                         ("decision=" in line or "INSTALLED" in line)]
        result["unit62_install"] = {"decision": "INSTALL", "installed": True,
                                    "elapsed_s": round(time.monotonic() - boot_started, 3),
                                    "receipts": install_lines}
        armed = next((line for line in text.splitlines()
                      if "[EXTFS-UNIT62] ARMED" in line), "")
        decision_line = next((line for line in text.splitlines()
                              if "[EXTFS-UNIT62] decision=" in line), "")
        if ("fix=1 probe=1" not in armed or "decision=INSTALL" not in decision_line
                or "disk_open=0" not in decision_line or "disk_volumes=0" not in decision_line
                or "classic_armed=0" not in decision_line):
            raise GateFailure("Unit-62 admission receipt does not prove the empty default path")
        if "[DISK-CLASSIC] install COMPLETE" in text or "[DISK-CLASSIC] armed image=" in text:
            raise GateFailure("classic initial-volume installer ran during Unit-62 validation")
        if "[EXTFS-UNIT62] put-away:" in text:
            raise GateFailure("Unit-62 probe=2 Put Away ran before runtime attach")
        if args.unit62_reachability_only:
            result["reachability"] = {"ready": True, "unit62_installed": True}
            result["verdict"] = "PASS"
            code = 0
            raise Unit62SeamComplete()
        socket_path = rpc.socket_path_from_log(text)
        if socket_path is None:
            raise Inconclusive("this run's boot log never announced an RPC endpoint")
        canonical = str(fixture.resolve())
        with rpc.RpcClient.connect(socket_path, timeout=30.0) as client:
            result["pre_attach_extfs"] = unit62_extfs_queue_receipt(
                probe, boot_log, "unit62-runtime-pre-attach")
            first = volumes.attach(client, canonical, read_only=False)
            if not first.ok or first.outcome != volumes.OUTCOME_OK:
                raise GateFailure(f"runtime attach failed: {first.describe()}")
            mounted = wait_for_mount(client, canonical, 180.0)
            result["attach"] = {"receipt": first.describe(),
                                "mount": unit62_runtime_receipt(
                                    volumes.volume_list(client), canonical, mounted.drive,
                                    mounted=True),
                                "queues": unit62_queue_receipt(
                                    probe, boot_log, "unit62-runtime-attach", mounted.drive,
                                    present=True),
                                "extfs": unit62_extfs_queue_receipt(
                                    probe, boot_log, "unit62-runtime-attach-extfs")}
            result["attach"]["extfs_write"] = unit62_extfs_write_receipt(
                probe, extfs_root, "U62AFTER.TXT", b"unit62-runtime-after-attach")
            again = volumes.attach(client, canonical, read_only=False)
            if (not again.ok or again.outcome != volumes.OUTCOME_ALREADY
                    or again.drive != mounted.drive):
                raise GateFailure(f"same-path runtime attach was not idempotent: {again.describe()}")
            result["idempotent_attach"] = {"receipt": again.describe(),
                                             "mount": unit62_runtime_receipt(
                                                 volumes.volume_list(client), canonical,
                                                 mounted.drive, mounted=True),
                                             "queues": unit62_queue_receipt(
                                                 probe, boot_log, "unit62-runtime-idempotent",
                                                 mounted.drive, present=True),
                                             "extfs": unit62_extfs_queue_receipt(
                                                 probe, boot_log, "unit62-runtime-idempotent-extfs")}
            dropped = volumes.detach(client, canonical)
            if not dropped.ok or dropped.outcome != volumes.OUTCOME_OK:
                raise GateFailure(f"runtime detach failed: {dropped.describe()}")
            result["detach"] = {"receipt": dropped.describe(),
                                "post_detach": unit62_runtime_receipt(
                                    volumes.volume_list(client), canonical, mounted.drive,
                                    mounted=False),
                                "queues": unit62_queue_receipt(
                                    probe, boot_log, "unit62-runtime-detach", mounted.drive,
                                    present=False),
                                "extfs": unit62_extfs_queue_receipt(
                                    probe, boot_log, "unit62-runtime-detach-extfs")}
            back = volumes.attach(client, canonical, read_only=False)
            if not back.ok or back.outcome != volumes.OUTCOME_OK or back.drive != mounted.drive:
                raise GateFailure(f"runtime re-attach did not reuse drive {mounted.drive}: {back.describe()}")
            remounted = wait_for_mount(client, canonical, 180.0)
            result["reattach"] = {"receipt": back.describe(),
                                   "mount": unit62_runtime_receipt(
                                       volumes.volume_list(client), canonical, remounted.drive,
                                       mounted=True),
                                   "queues": unit62_queue_receipt(
                                       probe, boot_log, "unit62-runtime-reattach", remounted.drive,
                                       present=True),
                                   "extfs": unit62_extfs_queue_receipt(
                                       probe, boot_log, "unit62-runtime-reattach-extfs")}
            result["reattach"]["extfs_write"] = unit62_extfs_write_receipt(
                probe, extfs_root, "U62REATT.TXT", b"unit62-runtime-after-reattach")
            final = volumes.detach(client, canonical)
            if not final.ok or final.outcome != volumes.OUTCOME_OK:
                raise GateFailure(f"final runtime detach failed: {final.describe()}")
            result["final_detach"] = {"receipt": final.describe(),
                                       "post_detach": unit62_runtime_receipt(
                                           volumes.volume_list(client), canonical, remounted.drive,
                                           mounted=False),
                                       "queues": unit62_queue_receipt(
                                           probe, boot_log, "unit62-runtime-final-detach",
                                           remounted.drive, present=False),
                                       "extfs": unit62_extfs_queue_receipt(
                                           probe, boot_log, "unit62-runtime-final-extfs")}
        result["verdict"] = "PASS"
        code = 0
    except Unit62SeamComplete:
        pass
    except GateFailure as exc:
        result.update(verdict="FAIL", reason=str(exc))
        code = 1
        log(f"\nFAIL: {exc}")
    except (Inconclusive, rpc.RpcError) as exc:
        result.update(verdict="INCONCLUSIVE", reason=str(exc))
        code = 4
        log(f"\nINCONCLUSIVE: {exc}")
    finally:
        ended = (stop_unit62_run(proc, run_dir, result.get("lease"))
                 if proc is not None else "not-started")
        result["ended"] = ended
        boot_log_path = run_dir / "boot.log" if run_dir is not None else None
        if boot_log_path is not None and boot_log_path.is_file():
            log_text = boot_log_path.read_text(errors="replace")
            result["bootLogReceipts"] = fast_path.receipts(
                log_text, runner="writable-volumes (unit62-runtime)")
            result["shutdown_receipts"] = {
                "powerdown": "[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete." in log_text,
                "dump_done": "[DUMP-DONE]" in log_text,
            }
            raw_lease = newworld.key_value_file(run_dir.parents[1] / "lease")
            result["terminal_lease"] = {key: raw_lease.get(key, "")
                                       for key in ("exit_status", "end", "emu_pid", "wrapper_pid")}
            if not control:
                try:
                    result["census"] = unit62_census_receipt(log_text)
                except Inconclusive as exc:
                    result["census"] = {"error": str(exc)}
                    if result["verdict"] == "PASS":
                        result.update(verdict="INCONCLUSIVE", reason=str(exc))
                        code = 4
            if result["verdict"] == "PASS" and (
                    ended != "guest-shutdown" or not all(result["shutdown_receipts"].values())):
                verdict, reason = unit62_terminal_verdict(
                    seam_only=control or args.unit62_reachability_only, ended=ended,
                    powerdown=result["shutdown_receipts"]["powerdown"],
                    dump_done=result["shutdown_receipts"]["dump_done"])
                result.update(verdict=verdict, reason=reason)
                code = 4 if verdict == "INCONCLUSIVE" else 1
            inconclusive_conditions = hle_disk.fatal_count(log_text) or "CANNOT MEASURE" in log_text
            product_faults = ("SIGSEGV" in log_text or "Unknown DiskControl" in log_text
                              or "Unknown DiskStatus" in log_text)
            # A product fault observed after the seam is decisive even if the
            # wrapper could not subsequently complete authenticated shutdown.
            # Do not let the cleanup classification hide that evidence.
            if product_faults:
                result.update(verdict="FAIL",
                              reason="run contained SIGSEGV or unknown disk-control/status evidence")
                code = 1
            elif result["verdict"] == "PASS" and inconclusive_conditions:
                result.update(verdict="INCONCLUSIVE",
                              reason="run contained fatal or cannot-measure evidence")
                code = 4
            for name in ("boot.log", "prefs", "launch"):
                source = run_dir / name
                if source.exists():
                    shutil.copy2(source, artifact_dir / name)
        elif run_dir is not None:
            # Lease publication can time out before the wrapper creates boot.log.
            # Keep the original identity error; synthesising a log-derived result
            # here would turn an unstarted/unknown run into a measurement claim.
            result["log_receipt"] = "unavailable: boot.log was not published"
        (artifact_dir / "result.json").write_text(
            json.dumps(result, indent=2, sort_keys=True, default=str) + "\n")
        log(f"unit62-runtime verdict: {result['verdict']} (ended {ended}); artifacts: {artifact_dir}")
    return code


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    # DISK ISOLATION FOR PARALLEL SLOTS. By default this gate runs in a UNIQUE
    # per-run dir under a stable root, so two runs in two boot slots never share a
    # path -- they read the same golden but each owns its own system.dsk clone and
    # fixtures. The old behaviour rmtree()'d one fixed dir at startup, which forced
    # every gate to hand-serialize. Pass --artifact-dir to pin an EXACT dir (legacy;
    # rmtree'd, never auto-cleaned) when you want a single stable location.
    parser.add_argument("--artifact-root", type=Path, default=ARTIFACT_ROOT,
                        help=f"stable parent for per-run artifact dirs (default "
                             f"{ARTIFACT_ROOT}); the age reaper sweeps orphans here")
    parser.add_argument("--artifact-dir", type=Path, default=None,
                        help="pin an EXACT artifact dir (legacy: rmtree'd at start, "
                             "no auto-clean). Default: a unique per-run dir under "
                             "--artifact-root so gates run in parallel across slots")
    parser.add_argument("--stage-cache-dir", type=Path, default=None,
                        help="override the shared `sheep stage` cache (diagnostic: point "
                             "parallel gates at one empty directory to prove cold-cache safety)")
    parser.add_argument("--binary", type=Path,
                        default=REPO / "SheepShaver/src/Unix/SheepShaver")
    parser.add_argument("--optical", type=Path, default=None,
                        help="disc to insert at runtime instead of the one `sheep stage` "
                             "builds. It must be data media: it is inserted into a "
                             "running guest, never handed to the ROM at launch")
    parser.add_argument("--system-disk", type=Path, default=DEFAULT_SYSTEM,
                        help="installed Mac OS 9.2.2 disk to boot as ATA device 0. It is "
                             "CLONED first; the original is never written to")
    parser.add_argument("--timeout", type=int, default=900)
    parser.add_argument("--settle", type=int, default=10)
    parser.add_argument("--unit62-runtime", action="store_true",
                        help="narrow #1650 runtime-attach validation: boot with only the "
                             "Unit-62 gate, then attach/detach/re-attach over #1012 RPC")
    parser.add_argument("--unit62-vmon-lane-zero", action="store_true",
                        help="for the narrow Unit-62 runtime arm only, explicitly run VM-on "
                             "with the synthetic vector lane disabled; this is a scoped "
                        "reachability condition, not a default-on result")
    parser.add_argument("--unit62-runtime-control", action="store_true",
                        help="with --unit62-runtime, omit only the Unit-62 install gate while "
                        "retaining its ExtFS probe as a matched readiness control")
    parser.add_argument("--unit62-reachability-only", action="store_true",
                        help="with --unit62-runtime, stop after the Finder/Unit-62 admission "
                        "seam; do not begin the later RPC lifecycle")
    parser.add_argument("--unit62-ready-timeout", type=int, default=240,
                        help="bounded Finder-readiness observation for --unit62-runtime "
                        "(seconds; a timeout is inconclusive)")
    parser.add_argument("--unit62-data-aperture", action="store_true",
                        help="with --unit62-runtime, explicitly arm the coupled host-aperture "
                        "transaction and composite-write gates for pre-Finder reachability")
    args = parser.parse_args()
    if (args.unit62_runtime_control or args.unit62_reachability_only) and not args.unit62_runtime:
        parser.error("--unit62-runtime-control and --unit62-reachability-only require --unit62-runtime")
    if args.unit62_vmon_lane_zero and not args.unit62_runtime:
        parser.error("--unit62-vmon-lane-zero requires --unit62-runtime")
    if args.unit62_data_aperture and not args.unit62_runtime:
        parser.error("--unit62-data-aperture requires --unit62-runtime")
    if args.unit62_data_aperture and not args.unit62_vmon_lane_zero:
        parser.error("--unit62-data-aperture requires --unit62-vmon-lane-zero for this VM-on arm")
    if args.unit62_data_aperture and not (args.unit62_runtime_control
                                          or args.unit62_reachability_only):
        parser.error("--unit62-data-aperture is reserved for a bounded control/reachability arm")
    if args.unit62_runtime_control and args.unit62_reachability_only:
        parser.error("the Unit-62-off control has no Unit-62 seam to measure")
    if (args.unit62_runtime_control or args.unit62_reachability_only) and not args.unit62_vmon_lane_zero:
        parser.error("the bounded #1650 control/reachability modes require --unit62-vmon-lane-zero")
    if args.unit62_ready_timeout <= 0:
        parser.error("--unit62-ready-timeout must be positive")
    if args.unit62_ready_timeout > args.timeout:
        parser.error("--unit62-ready-timeout must not exceed --timeout")

    # Per-run isolation vs. legacy pinned dir. The default routes each run to its
    # own unique dir under the stable root so concurrent slots never share a path;
    # an explicit --artifact-dir keeps the old exact-path behaviour for callers who
    # want one stable location (a single serial run).
    pinned_dir = args.artifact_dir is not None
    if pinned_dir:
        artifact_root = None
        artifact_dir = disk.reset_pinned_dir(args.artifact_dir)
    else:
        artifact_root = args.artifact_root.resolve()
        # Belt-and-suspenders: sweep run dirs a crash/kill leaked before adding ours.
        reaped = disk.prune_orphan_artifact_dirs(artifact_root, ARTIFACT_MAX_AGE_HOURS)
        if reaped:
            log(f"reaped {reaped} orphaned run dir(s) older than "
                f"{ARTIFACT_MAX_AGE_HOURS:g}h under {artifact_root}")
        artifact_dir = disk.allocate_artifact_dir(artifact_root, "wv")
    log(f"artifact dir: {artifact_dir}")
    if args.unit62_runtime:
        return run_unit62_runtime(args, artifact_dir)
    result: dict[str, object] = {"schema_version": 1, "verdict": "INCONCLUSIVE"}

    proc: subprocess.Popen[str] | None = None
    run_dir: Path | None = None
    code = 4
    try:
        if not args.binary.exists():
            raise Inconclusive(f"no emulator binary at {args.binary}; run `make build`")
        log("== disc fixture (staged by the product's own pipeline) ==")
        disc = (args.optical if args.optical is not None
                else stage_disc(artifact_dir, args.stage_cache_dir))
        if not disc.is_file():
            raise Inconclusive(f"no optical fixture at {disc}; the disc-coexistence "
                               "criterion cannot be measured without one")
        disc_name = optical_volume_name(disc)
        log(f"   {disc.name}, volume '{disc_name}'")

        fixture_a = artifact_dir / "ns1012-a.img"
        fixture_b = artifact_dir / "ns1012-b.img"
        build_fixture(fixture_a, VOLUME_A)
        build_fixture(fixture_b, VOLUME_B)
        log("== fixtures built; structural baseline ==")
        result["fixture_a_before"] = verify_structure(fixture_a, "A before")
        result["fixture_b_before"] = verify_structure(fixture_b, "B before")
        if not result["fixture_a_before"]["ok"] or not result["fixture_b_before"]["ok"]:
            raise Inconclusive("a fixture was already structurally dirty before the boot; "
                               "a later verdict would not be about this run")
        result["verifier_control"] = verifier_positive_control(fixture_b, artifact_dir)

        # P8's fixture: a real `sheep stage` APM image, attached as a COPY exactly the
        # way SheepStation attaches a writable Software Library title.
        title_image, title_cache_source, title_cache_digest = stage_writable_title(
            artifact_dir, args.stage_cache_dir)

        extfs_root = artifact_dir / "shared"
        extfs_root.mkdir()
        prefs = artifact_dir / "writable-volumes.prefs"
        prefs.write_text(PREFS_TEMPLATE.read_text().replace("{extfs_root}", str(extfs_root)))
        probe_dir = artifact_dir / "probe"
        probe_dir.mkdir()

        system_disk = clone_system_disk(args.system_disk, artifact_dir)

        # NO --optical. The disc goes in at runtime (see the DISC_VOLUME note):
        # anything in the drive at launch is something the ROM tries to boot from.
        # `--system` gives the empty packet drive at device 1 by itself -- the
        # shape an installed Mac has, and what the runtime insert requires.
        cmd = [str(SHEEP), "boot", "--profile", PROFILE, "--timeout", str(args.timeout),
               "--system", str(system_disk)]
        for key, value in (("NS_M18_DISK_CLASSIC", "1"),
                           ("NS_M18_DISK_CLASSIC_IMAGE", str(fixture_a)),
                           ("NS_M18_DISK_CLASSIC_DELAY", str(args.settle)),
                           ("NS_M18_DISK_VOLUME_PROBE_DIR", str(probe_dir)),
                           # #2096: the 9.2.2 source boots the failed-VM path; acknowledge its two
                           # startup alerts instead of letting each wait ~2 min past READY's cap.
                           *siliconsheep.STARTUP_MEMORY_ALERT_OVERLAY.items()):
            cmd += ["--env", f"{key}={value}"]
        cmd += ["--", "--prefs", str(prefs), "--label", "i1012-writable-volumes"]
        cmd = mark_test_boot(cmd)

        env = {**os.environ, "NS_SLOT_BINARY": str(args.binary)}
        log(f"[boot] {' '.join(cmd)}")
        proc = subprocess.Popen(cmd, cwd=REPO, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True, bufsize=1, env=env)
        reader = run_newworld.OutputReader(proc)
        boot_log = run_newworld.wait_for_launch(reader, proc, timeout=90.0)
        if boot_log is None:
            raise Inconclusive("the slot wrapper never published a boot log")
        run_dir = boot_log.parent
        log(f"[boot] run dir {run_dir}")
        result["run_dir"] = str(run_dir)

        text, ready = run_newworld.wait_for_text(boot_log, READY_MARKER, 240.0, proc)
        if ready is None:
            raise GateFailure("boot never reached a settled Finder")
        os_match = OS_MARKER.search(text)
        if os_match is None:
            raise GateFailure("boot reached Finder without an [SYSV] osVersion line")
        result["os_version"] = f"0x09{os_match.group('minor')}"
        log(f"[boot] guest reports osVersion={result['os_version']}")
        text, mounted = run_newworld.wait_for_text(boot_log, "[DISK-CLASSIC] MOUNTED", 240.0, proc)
        if mounted is None:
            raise GateFailure("the install-time volume never mounted; #1011's own path "
                              "failed, so nothing downstream is interpretable")
        install = hle_disk.parse(text)
        log(f"[P1] install-time volume mounted: drive={install.mounted_drive} "
            f"name={install.mounted_name!r}")
        if install.mounted_name != VOLUME_A:
            raise GateFailure(f"install-time volume is {install.mounted_name!r}, "
                              f"expected {VOLUME_A!r}")
        result["p1_install_volume"] = {"drive": install.mounted_drive,
                                       "name": install.mounted_name}

        socket_path = rpc.socket_path_from_log(text)
        if socket_path is None:
            raise Inconclusive("this run's boot log never announced an RPC endpoint")
        probe = disk_probe.GuestProbe(probe_dir)
        probe.ping(timeout=90.0)            # positive control before any silence is read
        log("[probe] guest channel answered")

        with rpc.RpcClient.connect(socket_path, timeout=30.0) as client:
            listing = volumes.volume_list(client)
            if not listing.driver_open:
                raise GateFailure("the driver reports itself not open after a mounted volume")
            entry_a = listing.by_path(str(fixture_a))
            if entry_a is None or not entry_a.mounted:
                raise GateFailure(f"volume A missing or unmounted in the report: {listing}")

            # -------- P2: a SECOND volume, attached after the driver is open --------
            log("[P2] attaching a second volume at runtime")
            attach = volumes.attach(client, str(fixture_b), read_only=False)
            log(f"     attach -> {attach.describe()}")
            if not attach.ok or attach.outcome != volumes.OUTCOME_OK:
                raise GateFailure(f"runtime attach failed: {attach.describe()} {attach.error}")
            if attach.drive == entry_a.drive:
                raise GateFailure("the second volume was given the SAME drive number as the "
                                  f"first ({attach.drive}); they cannot both be addressed")
            entry_b = wait_for_mount(client, str(fixture_b), 180.0)
            drive_b = entry_b.drive
            log(f"[P2] volume B mounted: drive={drive_b} name={entry_b.volume_name!r}")
            if entry_b.volume_name != VOLUME_B:
                raise GateFailure(f"volume B mounted as {entry_b.volume_name!r}")
            result["p2_runtime_attach"] = {"drive": drive_b, "name": entry_b.volume_name,
                                           "elapsed_ms": attach.elapsed_ms}

            # #1056: each same-path call must traverse a fresh mailbox lifecycle
            # and return one complete `already` frame. The read-only listing must
            # retain every disk-facing field; this observes, never invents, mount state.
            idempotent_replies = []
            previous_request_id = attach.request_id
            before_again = volumes.volume_list(client).by_path(str(fixture_b))
            for repeat in range(4):
                try:
                    again = volumes.attach(client, str(fixture_b), read_only=False)
                except rpc.RpcError as exc:
                    retained = boot_log.read_text(errors="replace")
                    request_id = getattr(client, "_volume_pending_request_id", None)
                    boundary = (volumes.classify_lifecycle(retained, request_id, False)
                                if request_id is not None else volumes.LOSS_INCONCLUSIVE)
                    result["p2_same_path_loss"] = {
                        "repeat": repeat + 1, "request_id": request_id,
                        "boundary": boundary, "client": str(exc),
                    }
                    raise Inconclusive(
                        f"same-path RPC {repeat + 1}/4 lost at {boundary}; "
                        f"request={request_id}; {exc}") from exc
                if again.outcome != volumes.OUTCOME_ALREADY or again.drive != drive_b:
                    raise GateFailure(f"re-attach {repeat + 1}/4 was not idempotent: "
                                      f"{again.describe()}")
                if (again.request_id <= previous_request_id
                        or again.dequeue_idle <= again.enqueue_idle
                        or not again.mailbox_completed or not again.mailbox_cleaned
                        or again.loss_boundary != "none"):
                    raise Inconclusive(
                        f"re-attach {repeat + 1}/4 lacks a complete independently-live "
                        f"mailbox lifecycle: {again}")
                previous_request_id = again.request_id
                after_again = volumes.volume_list(client).by_path(str(fixture_b))
                if after_again != before_again:
                    raise GateFailure("same-path attach changed the existing volume state: "
                                      f"before={before_again} after={after_again}")
                idempotent_replies.append({
                    "request_id": again.request_id,
                    "slot": again.mailbox_slot,
                    "enqueue_idle": again.enqueue_idle,
                    "dequeue_idle": again.dequeue_idle,
                    "drive": again.drive,
                })
            result["p2_same_path_rpc"] = idempotent_replies
            log("[P2] 4/4 same-path calls returned complete already frames on the same drive")

            # -------- P3: insert a DISC into the running guest, then coexistence ----
            #
            # This is the headline claim of the whole feature -- a writable volume
            # and a disc at the same time, which no existing path allows -- so it
            # is measured in the product's own configuration: the guest booted
            # from the hard disk, and the disc arrives afterwards through the
            # SHIPPED runtime optical insert, exactly as the Software Library does.
            before_disc = volume_names_now(probe, run_dir, "pre-disc")
            log(f"[P3] volumes before the disc: {sorted(before_disc)}")
            if disc_name in before_disc:
                raise Inconclusive(f"a volume named {disc_name!r} was mounted before the "
                                   "disc was inserted; the insert would prove nothing")
            inserted = volumes.optical_insert(client, str(disc))
            log(f"[P3] runtime optical insert -> {inserted}")
            if not inserted.get("ok"):
                raise GateFailure(
                    f"the shipped runtime optical insert refused the staged disc: "
                    f"{inserted.get('error')}. This is #513's path, not #1012's -- if the "
                    "tray was not empty the guest was booted with a disc in it")

            deadline = time.monotonic() + 180.0
            names: set[str] = set()
            attempt = 0
            while time.monotonic() < deadline:
                attempt += 1
                names = volume_names_now(probe, run_dir, f"coexist{attempt}")
                if disc_name in names:
                    break
                time.sleep(5.0)
            log(f"[P3] volumes present at one instant: {sorted(names)}")
            if disc_name not in names:
                # MEASURED on `heavy-finder`, and it is NOT this feature: the guest
                # never gains a drive queue element for the optical device at all,
                # so nothing owns it and nothing polls it. Across the whole run the
                # guest issued 2 TEST UNIT READY and 2 INQUIRY -- both at boot
                # enumeration -- and ZERO reads; the media-changed UNIT ATTENTION
                # (sense 6/28/00) our device raised was never collected.
                #
                # The contrast that names the cause: with a disc present AT LAUNCH
                # on this same profile, a DQE (drive 4, refnum -53) appears and the
                # disc mounts. The driver for the optical device is loaded once, at
                # boot, from the medium -- so a drive that is empty at boot never
                # gets one. That is the same wall #1009's runtime-attach spike
                # measured on ATA device 1 (its run X: 12 diskEvts, 0 sectors read).
                #
                # The shipped #513 path is not broken: it works in the product's
                # packaged VM, a full Mac OS 9.2.2 install whose System Folder
                # carries Apple's CD driver. It is this profile's minimal boot
                # volume that has nothing to notice the insert with.
                #
                # NOT FATAL, deliberately. One criterion that cannot be measured
                # here must not blind the four that can: the run continues, and the
                # verdict downgrades to INCONCLUSIVE at the end.
                reason = (f"the disc never mounted after the runtime insert (saw "
                          f"{sorted(names)}). The insert APPLIED at the machine layer "
                          "(ok/present/generation), but this profile's guest has no driver "
                          "for the optical device: no drive queue element for it at any "
                          "point, 2 TUR + 2 INQUIRY at boot only, 0 reads, unit-attention "
                          "never collected. Not a verdict about #1012 -- the coexistence "
                          "criterion cannot be measured on `heavy-finder` this way")
                log(f"[P3] NOT MEASURED: {reason}")
                result["p3_coexistence"] = {"measured": False, "reason": reason,
                                            "names": sorted(names), "insert": inserted}
            else:
                missing = [n for n in (VOLUME_A, VOLUME_B) if n not in names]
                if missing:
                    raise GateFailure(
                        f"the disc mounted but {missing} did not: {sorted(names)}. The disc "
                        "and a writable volume coexisting is the specific thing no existing "
                        "path allows, so this is the criterion")

                # The boot volume has to be in there too, or this is the weaker
                # claim the earlier boot-from-disc runs made. Identify it
                # structurally: a VCB that is neither ours, nor the disc, nor ExtFS.
                entries = hle_disk.parse(
                    (run_dir / "boot.log").read_text(errors="replace")
                ).volumes.get(f"coexist{attempt}", ())
                disc_refnums = {v.refnum for v in entries if v.name == disc_name}
                ours_refnum = listing.refnum
                outsiders = [v for v in entries
                             if v.refnum != ours_refnum and v.refnum not in disc_refnums
                             and v.refnum != EXTFS_REFNUM]
                if not outsiders:
                    raise GateFailure(
                        f"no volume outside this driver, the disc and ExtFS was mounted: "
                        f"{[(v.name, v.drive, v.refnum) for v in entries]}. The guest booted "
                        "from something other than the hard disk, which makes this the "
                        "weaker claim rather than the criterion")
                log(f"[P3] boot volume present too: "
                    f"{[(v.name, v.drive, v.refnum) for v in outsiders]}")
                result["p3_coexistence"] = {
                    "measured": True,
                    "names": sorted(names),
                    "all_vcbs": [{"name": v.name, "drive": v.drive, "refnum": v.refnum}
                                 for v in entries],
                    "boot_volume": [{"name": v.name, "drive": v.drive, "refnum": v.refnum}
                                    for v in outsiders],
                    "insert": inserted,
                }

            # -------- P4: a host-write round trip through the window ---------------
            before = probe.list_volume(drive_b).names()
            log(f"[P4] guest sees on B before: {before}")
            if HOST_FILE in before:
                raise Inconclusive(f"{HOST_FILE} was already on the volume")

            window = volumes.window_open(client, str(fixture_b))
            log(f"[P4] window open -> {window.describe()}")
            if window.outcome == volumes.OUTCOME_BUSY:
                raise Inconclusive(
                    "the window was refused as busy before the B1 phase, so the round trip "
                    "could not be measured. That is boundary B1 firing on background Finder "
                    "activity -- expected behaviour, but it makes THIS run inconclusive")
            if not window.ok:
                raise GateFailure(f"window open failed: {window.describe()} {window.error}")
            if not window.was_mounted:
                raise GateFailure("the window opened without unmounting anything, but the "
                                  "volume was reported mounted a moment earlier")

            host_add_file(fixture_b, VOLUME_B, HOST_FILE, HOST_BODY)
            log(f"[P4] host wrote {HOST_FILE} while the volume was unmounted")

            close = volumes.window_close(client, str(fixture_b))
            log(f"[P4] window close -> {close.describe()}")
            if not close.ok:
                raise GateFailure(f"re-present failed: {close.describe()} {close.error}")
            entry_b = wait_for_mount(client, str(fixture_b), 180.0)
            if entry_b.drive != drive_b:
                raise GateFailure(f"volume B came back on drive {entry_b.drive}, was {drive_b}")

            deadline = time.monotonic() + 90.0
            after: tuple[str, ...] = ()
            while time.monotonic() < deadline:
                after = probe.list_volume(entry_b.drive).names()
                if HOST_FILE in after:
                    break
                time.sleep(2.0)
            log(f"[P4] guest sees on B after: {after}")
            if HOST_FILE not in after:
                raise GateFailure(
                    f"the guest never saw the host's {HOST_FILE} after the window closed. "
                    "The whole mechanism is that a re-presented volume is RE-READ")
            stat = probe.stat(entry_b.drive, HOST_FILE)
            log(f"[P4] guest stat {HOST_FILE}: {stat.body}")
            if stat.field("err") != "0" or int(stat.field("lglen") or 0) != len(HOST_BODY):
                raise GateFailure(f"the guest sees {HOST_FILE} with the wrong size or an "
                                  f"error: {stat.body} (host wrote {len(HOST_BODY)} bytes)")
            # WHAT A DROPPED ANNOUNCEMENT MEASURED, and why there is no retry to
            # assert here. An earlier revision dropped this re-present's diskEvt on
            # purpose to exercise a bounded re-announcement in the driver. The
            # volume came back anyway with that retry never firing once: the
            # shipped #332 producer found the drive with no VCB and posted its own
            # diskEvt (`attempt=1/3`). The retry was deleted as dead code, and the
            # dependency is recorded at the re-present site instead.
            result["p4_round_trip"] = {
                "open_ms": window.elapsed_ms, "close_ms": close.elapsed_ms,
                "names_before": list(before), "names_after": list(after),
                "stat": stat.body,
            }

            # -------- P5: STRUCTURAL verification, not a listing -------------------
            log("[P5] structural verification of volume B after the round trip")
            structure = verify_structure(fixture_b, "B after round trip")
            result["p5_structure"] = structure
            if not structure["ok"]:
                raise GateFailure(
                    "volume B is structurally damaged after the coherence window: "
                    f"{structure['violations'][:5]}")

            # P8 runs HERE, ahead of P6 and P7, deliberately.
            #
            # It was written after P7 and a first run never reached it: P7's re-attach
            # remount did not happen (the #332 producer spent all three of its per-drive
            # attempts), Mac OS raised its unreadable-disk dialog, the Finder went modal
            # and the guest exited -- so the phase carrying the whole Software Library
            # claim measured nothing, for reasons that had nothing to do with it. Slice 1
            # met the same shape from the other direction ("P3 aborting the run blinds
            # P4-P7"). Order the load-bearing measurement ahead of the flaky one.
            # -------- P8: a REAL Library title, APM-wrapped, written BY THE GUEST ----
            #
            # Everything above runs on FLAT fixtures, which is what #1011 measured.
            # Every writable Library title is APM-wrapped, and the only thing that
            # reconciles the two is find_hfs_partition() inside the driver -- inherited,
            # never measured. This phase measures it, and measures the claim the whole
            # feature is sold on: what the guest writes is still there afterwards.
            log("[P8] attaching a real `sheep stage` APM title, writable")
            attached_c = volumes.attach(client, str(title_image), read_only=False)
            log(f"[P8] attach -> {attached_c.describe()}")
            if not attached_c.ok:
                raise GateFailure(
                    f"a `sheep stage` APM image would not attach: {attached_c.describe()} "
                    f"{attached_c.error}. Every writable Software Library title has this "
                    "shape, so this is the product's main path, not an edge case")

            # MOUNTED means a VCB names the drive -- never the attach's own `ok`.
            entry_c = wait_for_mount(client, str(title_image), 180.0)
            drive_c = entry_c.drive
            log(f"[P8] APM title mounted: drive={drive_c} name={entry_c.volume_name!r}")
            if entry_c.volume_name != TITLE_VOLUME:
                raise GateFailure(
                    f"the APM title mounted as {entry_c.volume_name!r}, not {TITLE_VOLUME!r}; "
                    "the driver read the wrong partition")

            # And a second, independent method: the guest's own File Manager.
            listed_c = probe.list_volume(drive_c)
            if listed_c.cannot_measure:
                raise Inconclusive(f"the guest probe could not read drive {drive_c}: "
                                   f"{listed_c.body}")
            log(f"[P8] guest sees: {listed_c.body}")
            if "About This Title" not in listed_c.names():
                raise GateFailure(
                    f"the guest mounted the APM title but cannot see its contents "
                    f"({listed_c.names()}); the partition offset is wrong somewhere")

            # THE GUEST WRITES. `hold` creates the file through the guest's own File
            # Manager and keeps it open; `release` closes it. Nothing host-side touches
            # this volume between here and the re-attach below.
            wrote = probe.hold(drive_c, GUEST_SAVE_FILE)
            log(f"[P8] guest write -> {wrote.body}")
            # `hold` reports create_err and open_err, NOT a single `err` -- asking for
            # the wrong field name would read "" and pass no matter what happened.
            if wrote.cannot_measure:
                raise Inconclusive(f"the guest probe could not write to drive {drive_c}: "
                                   f"{wrote.body}")
            if wrote.field("create_err") != "0" or wrote.field("open_err") != "0":
                raise GateFailure(f"the guest could not write to the APM title: "
                                  f"{wrote.body}")
            released_c = probe.release()
            log(f"[P8] guest closed the file -> {released_c.body}")
            if released_c.field("close_err") != "0":
                raise GateFailure(f"the guest could not close the file it wrote: "
                                  f"{released_c.body}")

            # Detach, which unmounts and therefore flushes, then bring it back.
            gone = volumes.detach(client, str(title_image))
            log(f"[P8] detach -> {gone.describe()}")
            if not gone.ok:
                raise GateFailure(f"the APM title would not detach: {gone.describe()} "
                                  f"{gone.error}")
            back = volumes.attach(client, str(title_image), read_only=False)
            if not back.ok:
                raise GateFailure(f"the APM title would not re-attach: {back.describe()}")
            entry_back = wait_for_mount(client, str(title_image), 180.0)
            log(f"[P8] re-attached: drive={entry_back.drive} "
                f"name={entry_back.volume_name!r}")

            survived = probe.stat(entry_back.drive, GUEST_SAVE_FILE)
            log(f"[P8] guest stat after the round trip -> {survived.body}")
            if survived.cannot_measure:
                raise Inconclusive("the guest probe could not stat the re-attached title: "
                                   f"{survived.body}")
            if survived.field("err") != "0":
                raise GateFailure(
                    f"the file the GUEST wrote is gone after a detach and re-attach "
                    f"({survived.body}). This is the claim the feature is sold on: "
                    "play a title, quit, come back to the save")

            # Re-attachment forces the guest File Manager to reopen the on-disk HFS+
            # catalog. The old raw check was HFS-Standard-only and could not observe
            # this product shape; retaining it would turn valid HFS+ into a false fail.

            # COPY-ON-ATTACH, checked here rather than asserted: the cache file the
            # working copy came from must be byte-identical after all of that.
            after_digest = cache_digest(title_cache_source)
            if after_digest != title_cache_digest:
                raise GateFailure(
                    "the Software Library cache image CHANGED while the guest wrote to its "
                    "working copy. Copy-on-attach is not real, and the content hash is a lie")
            log("[P8] the Library cache image is byte-identical")

            result["p8_writable_library_title"] = p8_result_record(
                drive=drive_c,
                volume_name=entry_c.volume_name,
                guest_write=wrote.body,
                survived_detach_reattach=survived.body,
            )
            closing = volumes.detach(client, str(title_image))
            if not closing.ok:
                raise GateFailure(f"final detach of the title failed: {closing.describe()}")

            # -------- P6: boundary B1 ---------------------------------------------
            held = probe.hold(entry_b.drive, HELD_FILE)
            log(f"[P6] guest holds a file open: {held.body}")
            if held.field("open_err") != "0" or held.field("fileref") in ("", "0"):
                raise Inconclusive(f"could not hold a file open on volume B ({held.body}); "
                                   "B1 cannot be exercised without one")
            refused = volumes.window_open(client, str(fixture_b))
            log(f"[P6] window open with a file held -> {refused.describe()}")
            if not refused.busy:
                raise GateFailure(
                    "with a file held open inside Mac OS the window was NOT refused: "
                    f"{refused.describe()}. B1 says PBUnmountVol answers -47 here, and a "
                    "host write must be refused rather than forced")
            if refused.os_err != volumes.FBSY_ERR:
                raise GateFailure(f"refused-busy carried os_err={refused.os_err}, "
                                  f"expected {volumes.FBSY_ERR}")
            if not refused.error:
                raise GateFailure("refused-busy carried no explanation for the user")

            released = probe.release()
            log(f"[P6] guest released the file: {released.body}")
            granted = volumes.window_open(client, str(fixture_b))
            log(f"[P6] window open after release -> {granted.describe()}")
            if not granted.ok:
                raise GateFailure(
                    "the identical call after releasing the file did not succeed "
                    f"({granted.describe()}), so the refusal above cannot be attributed to "
                    "the held file")
            reclosed = volumes.window_close(client, str(fixture_b))
            if not reclosed.ok:
                raise GateFailure(f"re-present after the B1 control failed: {reclosed.describe()}")
            result["p6_boundary_b1"] = {
                "refused": refused.describe(), "os_err": refused.os_err,
                "explanation": refused.error, "granted_after_release": granted.describe(),
            }
            wait_for_mount(client, str(fixture_b), 180.0)

            # -------- P7: detach ---------------------------------------------------
            detached = volumes.detach(client, str(fixture_b))
            log(f"[P7] detach -> {detached.describe()}")
            if not detached.ok:
                raise GateFailure(f"detach failed: {detached.describe()} {detached.error}")
            listing = volumes.volume_list(client)
            if listing.by_path(str(fixture_b)) is not None:
                raise GateFailure("volume B is still in the report after a successful detach")

            # Our OWN report saying the volume is gone is not evidence about the
            # GUEST's drive queue, and the queue is where this went wrong once:
            # the historical #1013 experiment called 0xA96F (_Enqueue), not
            # 0xA96E (_Dequeue), and re-enqueueing the linked DQE left the queue
            # a one-element CYCLE that took Apple's own drives out of the walk.
            # Detach leaves an EMPTY DRIVE, so the post-condition is
            # precise: our drive is still there, reports NO MEDIUM, and Apple's
            # entries are still reachable.
            probe.dump_queues("post-detach")
            time.sleep(1.0)
            text = (run_dir / "boot.log").read_text(errors="replace")
            queues = hle_disk.parse(text)
            after_detach = queues.drives.get("post-detach", ())
            ours = [e for e in after_detach if e.drive == drive_b]
            if len(ours) != 1:
                raise GateFailure(
                    f"expected exactly one drive-queue entry for drive {drive_b} after the "
                    f"detach, saw {len(ours)}: {ours}. More than one means the queue was "
                    "corrupted into a cycle")
            if ours[0].in_place != 0:
                raise GateFailure(f"drive {drive_b} still reports a medium in place after "
                                  f"the detach: {ours[0]}")
            if not [e for e in after_detach if e.refnum != listing.refnum]:
                raise GateFailure(
                    f"no drive outside this driver is reachable in the queue after the "
                    f"detach: {after_detach}. Apple's entries have been lost")
            result["p7_drive_queue_after_detach"] = [e.__dict__ for e in after_detach]

            # Re-attaching must REUSE the empty drive rather than strand it, or
            # every attach/detach cycle leaves another drive in the guest's queue
            # and burns a drive number.
            reattach = volumes.attach(client, str(fixture_b), read_only=False)
            log(f"[P7] re-attach after detach -> {reattach.describe()}")
            if not reattach.ok:
                raise GateFailure(f"re-attach after detach failed: {reattach.describe()}")
            if reattach.drive != drive_b:
                raise GateFailure(
                    f"re-attach took drive {reattach.drive} instead of reusing the empty "
                    f"drive {drive_b} the detach left behind")
            regained = wait_for_mount(client, str(fixture_b), 180.0)
            log(f"[P7] re-attached volume mounted again: {regained.volume_name!r}")
            result["p7_reattach"] = {"drive": reattach.drive, "name": regained.volume_name}
            final = volumes.detach(client, str(fixture_b))
            if not final.ok:
                raise GateFailure(f"final detach failed: {final.describe()}")
            entry_a = listing.by_path(str(fixture_a))
            if entry_a is None or not entry_a.mounted:
                raise GateFailure("detaching B disturbed volume A: "
                                  f"{entry_a}")
            log("[P7] volume B gone, volume A still mounted")

            # A guest block request refused mid-window would mean the guest reached
            # for a volume the host was rewriting. The sequence unmounts first, so
            # this is expected to be exactly 0 -- measured, not assumed.
            result["window_refusals"] = listing.window_refusals
            if listing.window_refusals:
                raise GateFailure(
                    f"{listing.window_refusals} guest block request(s) were refused while a "
                    "host write window was open; the guest was still reaching for the volume")
            result["p7_detach"] = {"volume_a_still_mounted": True}


            # -------- P9: how often does a re-attach actually remount? --------------
            #
            # Measured twice, on different runs and once on an uncontended host: the
            # re-presented volume never gets a VCB, the shipped #332 producer spends all
            # three of its per-drive attempts, Mac OS raises its unreadable-disk dialog
            # and the Finder goes MODAL for the rest of the session. On a feature that
            # defaults on, that ends the user's session -- so the rate is worth knowing
            # even though the root cause is not chased here.
            #
            # Retain every attempted cycle. Only the complete historical signature
            # is a product failure; control loss is explicitly inconclusive.
            log("[P9] re-attaching residue-bearing volume B for repeated cycles")
            cycles: list[dict[str, object]] = []

            def p9_control(label: str, operation: Callable[[], T]) -> T:
                try:
                    return operation()
                except Exception as exc:                    # noqa: BLE001
                    result["p9_reattach_cycles"] = {
                        "cycles": cycles,
                        "remounted": sum(1 for cycle in cycles if cycle.get("mounted")),
                        "attempted": len(cycles),
                        "deadline_s": REATTACH_DEADLINE_S,
                        "failure_reproduced": False,
                        "reproduction_verdict": "INCONCLUSIVE",
                        "control_failure": f"{label}: {exc}",
                    }
                    raise Inconclusive(f"P9 {label} transport/control failure: {exc}") from exc

            p9_start = p9_control(
                "initial attach", lambda: volumes.attach(
                    client, str(fixture_b), read_only=False))
            if not p9_start.ok:
                result["p9_reattach_cycles"] = {
                    "cycles": [], "remounted": 0, "attempted": 0,
                    "deadline_s": REATTACH_DEADLINE_S,
                    "failure_reproduced": False,
                    "reproduction_verdict": "INCONCLUSIVE",
                    "control_failure": p9_start.describe(),
                }
                raise Inconclusive(f"P9 could not restore volume B: {p9_start.describe()}")
            try:
                wait_for_mount(client, str(fixture_b), REATTACH_DEADLINE_S)
            except (GateFailure, Inconclusive) as exc:
                result["p9_reattach_cycles"] = {
                    "cycles": [], "remounted": 0, "attempted": 0,
                    "deadline_s": REATTACH_DEADLINE_S,
                    "failure_reproduced": False,
                    "reproduction_verdict": "INCONCLUSIVE",
                    "control_failure": f"initial mount setup: {exc}",
                }
                raise Inconclusive(f"P9 initial mount setup failed: {exc}") from exc

            log("[P9] cycling volume B after P4 coherence and P6 hold/release residues")
            for cycle in range(1, REATTACH_CYCLES + 1):
                before_lines = p9_control(
                    f"cycle {cycle} baseline log read",
                    lambda: (run_dir / "boot.log").read_text(
                        errors="replace").splitlines())
                cycle_log_start = len(before_lines)
                dropped = p9_control(
                    f"cycle {cycle} detach",
                    lambda: volumes.detach(client, str(fixture_b)))
                stop_after_evidence = False
                cleanup_after_evidence = False
                if not dropped.ok:
                    cycles.append({"cycle": cycle, "phase": "detach",
                                   "outcome": dropped.outcome, "mounted": False,
                                   "control_failure": True})
                    log(f"[P9] cycle {cycle}: detach refused ({dropped.outcome}); stopping")
                    stop_after_evidence = True
                else:
                    again = p9_control(
                        f"cycle {cycle} attach",
                        lambda: volumes.attach(client, str(fixture_b), read_only=False))
                    if not again.ok:
                        cycles.append({"cycle": cycle, "phase": "attach",
                                       "outcome": again.outcome, "mounted": False,
                                       "control_failure": True})
                        log(f"[P9] cycle {cycle}: attach refused ({again.outcome}); stopping")
                        stop_after_evidence = True
                    else:
                        try:
                            entry = wait_for_mount(client, str(fixture_b), REATTACH_DEADLINE_S)
                            cycles.append({"cycle": cycle, "phase": "mount",
                                           "outcome": "mounted", "drive": entry.drive,
                                           "mounted": True})
                            log(f"[P9] cycle {cycle}: remounted on drive {entry.drive}")
                        except GateFailure:
                            # Preserve the failed presentation before recovery mutates it.
                            listing_now = p9_control(
                                f"cycle {cycle} failed-mount listing",
                                lambda: volumes.volume_list(client))
                            entry_now = listing_now.by_path(str(fixture_b))
                            cycles.append({
                                "cycle": cycle, "phase": "mount",
                                "outcome": "never-mounted", "mounted": False,
                                "still_installed": bool(entry_now and entry_now.installed),
                                "mount_state": entry_now.mount_state if entry_now else "absent",
                            })
                            log(f"[P9] cycle {cycle}: NEVER REMOUNTED within "
                                f"{REATTACH_DEADLINE_S}s -- installed="
                                f"{bool(entry_now and entry_now.installed)} "
                                f"state={entry_now.mount_state if entry_now else 'absent'}")
                            cleanup_after_evidence = True
                            stop_after_evidence = True
                # Retain producer and consumer evidence for this exact episode.
                tag = f"p9-b-cycle-{cycle}"
                cycle_record = cycles[-1]
                cycle_record["target_drive"] = drive_b
                cycle_record["evidence_controls"] = {}

                def observe_control(name: str, operation: Callable[[], T]) -> T | None:
                    try:
                        value = operation()
                        cycle_record["evidence_controls"][name] = True
                        return value
                    except Exception as exc:                # noqa: BLE001
                        cycle_record["evidence_controls"][name] = False
                        cycle_record["control_failure"] = f"{name}: {exc}"
                        log(f"[P9] cycle {cycle}: evidence control {name} failed: {exc}")
                        return None

                observe_control("queue_dump", lambda: probe.dump_queues(tag))
                time.sleep(1.0)
                all_lines = observe_control(
                    "log_read", lambda: (run_dir / "boot.log").read_text(
                        errors="replace").splitlines())
                cycle_lines = all_lines[cycle_log_start:] if all_lines is not None else []
                queues = observe_control(
                    "queue_parse", lambda: hle_disk.parse("\n".join(cycle_lines)))
                app_events = observe_control(
                    "modal_parse", lambda: [event for line in cycle_lines
                                             if (event := observe.parse_app(line)) is not None])
                cycle_record["dqe"] = ([e.__dict__ for e in queues.drives.get(tag, ())]
                                       if queues is not None else [])
                cycle_record["vcb"] = ([e.__dict__ for e in queues.volumes.get(tag, ())]
                                       if queues is not None else [])
                cycle_record["automount_attempts"] = [line for line in cycle_lines
                                                       if "(#332)" in line
                                                       and f"drive={drive_b} " in line]
                cycle_record["modal_events"] = ([event.__dict__ for event in app_events
                                                  if event.modal]
                                                 if app_events is not None else [])
                listing_now = observe_control(
                    "mount_list", lambda: volumes.volume_list(client))
                state_now = (listing_now.by_path(str(fixture_b))
                             if listing_now is not None else None)
                cycle_record["mount_state_observed"] = (
                    state_now.mount_state if state_now else "unavailable")
                alive = observe_control("guest_ping", lambda: probe.ping(timeout=60.0))
                if alive is not None:
                    cycle_record["guest_liveness"] = alive.body
                    cycle_record["guest_responsive"] = True
                else:
                    cycle_record["guest_responsive"] = False
                    cycle_record["guest_liveness"] = ""
                # Recovery is destructive: keep it after the DQE/VCB/attempt/modal/
                # mount/liveness snapshot and record it separately.
                if cleanup_after_evidence:
                    recovered = p9_control(
                        f"cycle {cycle} cleanup detach",
                        lambda: volumes.detach(client, str(fixture_b)))
                    recovered_canonical_path = (
                        str(Path(recovered.path).resolve()) if recovered.path else "")
                    expected_canonical_path = str(fixture_b.resolve())
                    cleanup_identity_match = (
                        recovered_canonical_path == expected_canonical_path
                        and recovered.drive == drive_b)
                    cycle_record["cleanup"] = {
                        "operation": "detach", "ok": recovered.ok,
                        "outcome": recovered.outcome,
                        "path": recovered.path,
                        "canonical_path": recovered_canonical_path,
                        "drive": recovered.drive,
                        "identity_match": cleanup_identity_match,
                        "receipt": recovered.describe(),
                    }
                    if not recovered.ok or not cleanup_identity_match:
                        cycle_record["control_failure"] = True
                    log(f"[P9] cycle {cycle}: post-snapshot cleanup detach -> "
                        f"{recovered.outcome}")
                if stop_after_evidence or not cycle_record.get("mounted"):
                    break
            mounted_cycles = sum(1 for c in cycles if c.get("mounted"))
            log(f"[P9] {mounted_cycles}/{len(cycles)} cycles remounted")
            reproduction_verdict = classify_p9_cycles(cycles, REATTACH_CYCLES)
            result["p9_reattach_cycles"] = {
                "cycles": cycles, "remounted": mounted_cycles, "attempted": len(cycles),
                "deadline_s": REATTACH_DEADLINE_S,
                "residue": "volume B after P4 coherence window and P6 held-file release",
                "failure_reproduced": reproduction_verdict == "REPRODUCED",
                "reproduction_verdict": reproduction_verdict,
                "qemu_boundary": ("QEMU lacks NewSheep's host attach/re-present and "
                                  "SheepStation RPC producer; it cannot cover this sequence"),
            }
            # The guest must still be usable afterwards, whatever the rate was: a modal
            # unreadable-disk dialog is how this ends a session, and `ping` is answered by
            # the guest's own File Manager, so a modal Finder cannot fake it.
            result["p9_reattach_cycles"]["post_cycle_controls"] = {}
            try:
                alive = probe.ping(timeout=60.0)
                log(f"[P9] guest still answering after the cycles: {alive.body}")
                result["p9_reattach_cycles"]["guest_responsive_after"] = True
                result["p9_reattach_cycles"]["post_cycle_controls"]["guest_ping"] = True
            except Exception as exc:                        # noqa: BLE001
                result["p9_reattach_cycles"]["guest_responsive_after"] = False
                result["p9_reattach_cycles"]["guest_error"] = str(exc)
                result["p9_reattach_cycles"]["post_cycle_controls"]["guest_ping"] = False
                result["p9_reattach_cycles"]["failure_reproduced"] = False
                result["p9_reattach_cycles"]["reproduction_verdict"] = "INCONCLUSIVE"
                reproduction_verdict = "INCONCLUSIVE"
                log(f"[P9] the guest stopped answering after the cycles: {exc}")

            # Leave the persistent-DQE path detached. A failed-presentation arm
            # may already have done this after retaining its evidence.
            prior_cleanup = cycles[-1].get("cleanup") if cycles else None
            final_detach = p9_control(
                "final detach",
                lambda: finalize_p9_detach(
                    lambda: volumes.detach(client, str(fixture_b)),
                    prior_cleanup if isinstance(prior_cleanup, dict) else None,
                    str(fixture_b), drive_b))
            finish_p9_phase(
                result["p9_reattach_cycles"], final_detach, reproduction_verdict)

        coexistence = result.get("p3_coexistence", {})
        if not isinstance(coexistence, dict) or not coexistence.get("measured"):
            # Everything measurable passed, but an acceptance criterion was not
            # measured. That is not a pass: it is a run that could not answer.
            result["verdict"] = "INCONCLUSIVE"
            code = 4
            result["reason"] = ("every measurable phase passed, but disc coexistence was "
                                "NOT measured on this profile: "
                                + str(coexistence.get("reason", "no P3 result")))
            log(f"\nINCONCLUSIVE: {result['reason']}")
        else:
            result["verdict"] = "PASS"
            code = 0
    except GateFailure as exc:
        result["verdict"] = "FAIL"
        result["reason"] = str(exc)
        log(f"\nFAIL: {exc}")
        code = 1
    except Inconclusive as exc:
        result["verdict"] = "INCONCLUSIVE"
        result["reason"] = str(exc)
        log(f"\nINCONCLUSIVE: {exc}")
        code = 4
    finally:
        ended = "not-started"
        if proc is not None:
            ended = stop_run(proc, run_dir)
        result["ended"] = ended
        boot_log_path = run_dir / "boot.log" if run_dir is not None else None
        text = (boot_log_path.read_text(errors="replace")
                if boot_log_path is not None and boot_log_path.is_file() else None)
        if text is not None:
            result["bootLogReceipts"] = fast_path.receipts(text, runner="writable-volumes")
            result["shutdown_receipts"] = hle_disk.shutdown_receipts(text)
        shutdown_fault = hle_disk.shutdown_problem(ended, text)
        if shutdown_fault is not None and result["verdict"] == "PASS":
            # A volume feature that leaves Mac OS unable to shut down is a
            # product failure, not a harness inconvenience -- it is how the
            # drive-queue corruption above first showed itself.
            result["verdict"] = "FAIL"
            code = 1
            result["reason"] = (f"the guest did not shut down cleanly ({shutdown_fault}); "
                                "every volume phase passed, so the fault is in what the run "
                                "left behind rather than in the operations themselves")
            log(f"\nFAIL: {result['reason']}")
        if run_dir is not None:
            for artefact in ("boot.log", "prefs", "launch"):
                source = run_dir / artefact
                if source.exists():
                    shutil.copy2(source, artifact_dir / artefact)
        if text is not None:
            fatals = hle_disk.fatal_count(text)
            result["fatal_count"] = fatals
            if fatals and result["verdict"] != "INCONCLUSIVE":
                # A pre-S2b abort makes every product verdict above meaningless,
                # including a PASS. Downgrade rather than report it.
                result["verdict"] = "INCONCLUSIVE"
                code = 4
                result["reason"] = (f"boot hit {fatals} '{hle_disk.FATAL_MARKER}' -- a "
                                    "pre-S2b abort. This run proves nothing; re-run.")
                log(f"\nINCONCLUSIVE: {result['reason']}")
        (artifact_dir / "result.json").write_text(
            json.dumps(result, indent=2, sort_keys=True, default=str) + "\n")
        log(f"verdict: {result['verdict']} (ended {ended}); artifacts: {artifact_dir}")
        # Reclaim the per-run dir (incl. the multi-GB system.dsk clone) on success;
        # keep it on any non-PASS verdict, or when NS_E2E_KEEP_ARTIFACTS is set, so a
        # failure's logs survive for diagnosis. A pinned --artifact-dir is never auto-
        # cleaned (the caller chose a stable location on purpose).
        if artifact_root is not None:
            keep = disk.keep_artifacts_requested() or result["verdict"] != "PASS"
            if keep:
                log(f"keeping artifacts (verdict={result['verdict']}, "
                    f"NS_E2E_KEEP_ARTIFACTS={os.environ.get('NS_E2E_KEEP_ARTIFACTS', '')!r})")
            elif disk.cleanup_artifact_dir(artifact_dir, artifact_root):
                log(f"cleaned up per-run artifact dir {artifact_dir}")
    # `code` is settled in the finally block, which can downgrade a PASS to
    # INCONCLUSIVE when the boot turns out to have aborted before S2b.
    return code


if __name__ == "__main__":
    sys.exit(main())
