#!/usr/bin/env python3
"""#1010 gate: the classic HLE `.Disk` driver presents a writable volume on NewWorld native.

TWO ARMS, because one proves nothing on its own:

  OFF  NS_M18_DISK_CLASSIC=0, WITH the fixture image supplied. Asserts the boot reaches
       the 9.2.1 Finder and the feature emits NOTHING at all.

       THE 0 AND THE IMAGE ARE BOTH LOAD-BEARING (#1012). This arm used to pass an EMPTY
       environment and lean on the flag defaulting to off. #1012 flipped that default ON,
       which would have left this arm silently measuring nothing: a default-ON boot with
       no image is inert for want of an image, so the arm would still have gone green
       while no longer being a control for the flag at all. Supplying the image and
       setting the flag to 0 makes it a real one -- there IS something to present, and the
       opt-out is the only reason nothing happens.
  ON   NS_M18_DISK_CLASSIC=1 with a fixture image. Asserts, each against a value measured
       at its own site:
         1. the driver installs at a refnum that is NOT the one ExtFS stamps on its DQE;
         2. Apple's drive-queue and volume-queue entries are unchanged across the install;
         3. the guest mounts our volume by itself (its own accRun, not a host nudge);
         4. DiskIconAddr is non-null, so DiskControl(22) hands the Finder a real icon;
         5. the guest's Desktop Manager builds Desktop DB/DF on the volume;
         6. ExtFS file I/O works AFTER the install, with the pre-install pass as its
            positive control.

TWO MEASUREMENT HAZARDS THIS GATE IS BUILT AROUND
-------------------------------------------------
1. `machfs`'s catalog walk SILENTLY OMITS Desktop DB/Desktop DF even when they are
   present -- it prints a confident zero and reports a working feature as broken. The
   detector here is a raw catalog-key search (sse2e.hfs_catalog), and it runs a POSITIVE
   CONTROL on a known-good image first: if the instrument cannot find the records on a
   volume that certainly has them, this run is INCONCLUSIVE, not a failure.
2. Roughly one boot in three aborts before S2b and produces a plausible-looking but
   meaningless log. `EXC-NK] FATAL` is counted on EVERY boot before any result is read.

The fixture starts with Desktop DB = 0, verified on the host before the boot, so a
post-boot count is a change this run caused rather than something the fixture shipped.
"""
from __future__ import annotations

import argparse
import json
import os
import signal
import shutil
import subprocess
import sys
import time
from pathlib import Path

import machfs

from sse2e.harness_boot import TEST_BOOT_ARG, mark_test_boot  # noqa: E402,F401
from sse2e import disk, fast_path, hfs_catalog, hle_disk, newworld

import run_newworld


HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
SHEEP = HERE.parent / "tools" / "sheep"
PREFS_TEMPLATE = REPO / "SheepShaver/tools/prefs-templates/newworld-hle-disk.prefs"
PROFILE = "heavy-finder"
# Stable parent for per-run artifact dirs. Each run gets a UNIQUE dir under this
# root so concurrent boot slots never share a path (they read the same golden but
# each owns its own fixtures); the root is only created and swept by the age
# reaper, never rmtree'd wholesale. See sse2e/disk.py and run_isolation tests.
ARTIFACT_ROOT = Path("/tmp/e2e-hle-disk")
ARTIFACT_MAX_AGE_HOURS = 6.0
VOLUME_NAME = "NS1010"
READY_MARKER = "[READY] desktop settled"
OS_MARKER = "[SYSV] osVersion=0x0921"

# Images this repo's own e2e suite boots and writes to, so their Desktop Manager files are
# certainly present. Used ONLY as an instrument control -- never as the subject.
POSITIVE_CONTROLS = (
    Path("/Users/Shared/macemu/e2e-apps.dsk"),
    Path("/Users/Shared/macemu/e2e-games-installed.hfs"),
)


class GateFailure(RuntimeError):
    """A measured product failure."""


class Inconclusive(RuntimeError):
    """The gate could not measure; this is NOT a product verdict."""


def log(message: str) -> None:
    print(message, flush=True)


# --------------------------------------------------------------------------- fixture


def build_fixture(path: Path, size_mb: int = 16) -> None:
    """A bare HFS volume: no APM wrapper, so find_hfs_partition() takes its flat path.

    `desktopdb=False` matters: machfs can stamp its own Desktop database, which would
    hand this gate the very artefact it is trying to observe the guest create.
    """
    volume = machfs.Volume()
    volume.name = VOLUME_NAME
    readme = machfs.File()
    readme.data = b"NewSheep #1010 HLE .Disk fixture\r"
    readme.type = b"TEXT"
    readme.creator = b"ttxt"
    volume["README.txt"] = readme
    path.write_bytes(volume.write(size_mb * 1024 * 1024, align=512,
                                  desktopdb=False, bootable=False))


def instrument_positive_control() -> dict[str, object]:
    """Prove the Desktop DB detector fires before believing any negative from it."""
    results: dict[str, object] = {}
    fired = False
    for image in POSITIVE_CONTROLS:
        if not image.exists():
            results[image.name] = "absent"
            continue
        try:
            found = hfs_catalog.desktop_database(image)
        except hfs_catalog.CatalogUnreadable as exc:
            results[image.name] = f"unreadable: {exc}"
            continue
        results[image.name] = {"desktop_db": found.desktop_db, "desktop_df": found.desktop_df}
        log(f"  instrument control: {found.describe()}")
        if found.present:
            fired = True
    if not fired:
        raise Inconclusive(
            "the Desktop DB detector did not fire on ANY known-good image "
            f"({results}) -- a zero on the fixture would prove nothing")
    return results


# --------------------------------------------------------------------------- one arm


def emulator_pid(run_dir: Path) -> int | None:
    """PID of THIS run's emulator, from the slot's own lease file.

    Never `pgrep -f`: it matches itself, and other agents run their own instances.
    """
    lease = newworld.key_value_file(run_dir.parents[1] / "lease")
    value = lease.get("emu_pid", "")
    return int(value) if value.isdigit() else None


def wait_for_exit(proc: subprocess.Popen[str], timeout: float) -> bool:
    try:
        proc.wait(timeout=timeout)
        return True
    except subprocess.TimeoutExpired:
        return False


def stop_run(proc: subprocess.Popen[str], run_dir: Path | None, clean: bool) -> str:
    """End this run. `clean` asks the guest to shut down; otherwise terminate the wrapper."""
    outcome = "wrapper-terminated"
    pid = emulator_pid(run_dir) if run_dir is not None else None
    if clean and pid is not None:
        try:
            os.kill(pid, signal.SIGUSR1)        # authentic guest shutdown request
            outcome = "guest-shutdown"
        except ProcessLookupError:
            outcome = "already-exited"
        if wait_for_exit(proc, 90.0):
            return outcome
        outcome = "guest-shutdown-timed-out"
    if proc.poll() is None:
        proc.terminate()
        if not wait_for_exit(proc, 30.0):
            proc.kill()
            wait_for_exit(proc, 10.0)
    if proc.stdout is not None:
        proc.stdout.close()
    return outcome


def capture_desktop(run_dir: Path, out: Path) -> None:
    """Archive the guest desktop as rendering EVIDENCE, not as an assertion.

    The gate's icon criterion is DiskIconAddr != 0, measured at the site that hands
    the pointer to the Finder (DiskControl selector 22). Asserting on pixels would
    need a golden image of a copyrighted desktop, so this only files the frame
    beside the log so a reviewer can look at the icon. A failure to capture is
    never a product verdict -- it is recorded and the run continues.

    NOTE: `tools/screenshot.sh`'s built-in defaults produce a fully black PNG on
    this profile (wrong framebuffer address). Capture over VNC instead.
    """
    try:
        from sse2e import session as session_mod  # noqa: PLC0415
        port_text = newworld.pref_value(run_dir / "prefs", "vncport")
        legacy_port = int(port_text) if port_text and port_text.isdigit() else None
        if session_mod.resolve_console_transport() == "vnc" and legacy_port is None:
            log("  desktop capture skipped: this run has no VNC listener")
            return
        vnc = session_mod.open_console_for_log(
            run_dir / "boot.log",
            legacy_port=legacy_port,
        )
        try:
            vnc.capture(str(out))
        finally:
            vnc.close()
        assessment = newworld.assess_frame(out)
        log(f"  desktop captured -> {out} "
            f"({assessment.width}x{assessment.height}, "
            f"non_black={assessment.non_black_fraction:.3f})")
    except Exception as exc:                                   # noqa: BLE001
        log(f"  desktop capture unavailable ({exc!r}); no rendering artefact filed")


def run_arm(name: str, env_extra: dict[str, str], prefs: Path, artifact_dir: Path,
            timeout: int, binary: Path, wait_for_mount: bool,
            dwell_seconds: int) -> tuple[str, Path, str]:
    """Boot one arm and return (boot log text, run dir, how the run ended)."""
    arm_dir = artifact_dir / name
    arm_dir.mkdir(parents=True, exist_ok=True)

    cmd = [str(SHEEP), "boot", "--profile", PROFILE, "--timeout", str(timeout)]
    for key, value in env_extra.items():
        cmd += ["--env", f"{key}={value}"]
    from sse2e import session as session_mod  # noqa: PLC0415
    console_env: dict[str, str] = {}
    session_mod.apply_console_transport_env(console_env)
    for key, value in console_env.items():
        cmd += ["--env", f"{key}={value}"]
    # `--` first: sheep's own parser would otherwise swallow the prefs path as a bare
    # positional and hand ss-slot-boot a dangling `--prefs`.
    cmd += ["--", "--prefs", str(prefs), "--label", f"i1010-hle-{name}"]
    cmd = mark_test_boot(cmd)

    env = {**os.environ, "NS_SLOT_BINARY": str(binary)}
    log(f"[{name}] {' '.join(cmd)}")
    proc = subprocess.Popen(cmd, cwd=REPO, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True, bufsize=1, env=env)
    reader = run_newworld.OutputReader(proc)
    run_dir: Path | None = None
    ended = "not-started"
    try:
        boot_log = run_newworld.wait_for_launch(reader, proc, timeout=60.0)
        if boot_log is None:
            raise Inconclusive(f"[{name}] the slot wrapper never published a boot log")
        run_dir = boot_log.parent
        log(f"[{name}] run dir {run_dir}")

        text, ready = run_newworld.wait_for_text(boot_log, READY_MARKER, 180.0, proc)
        if ready is None:
            raise GateFailure(f"[{name}] boot never reached a settled Finder")
        if OS_MARKER not in text:
            raise GateFailure(f"[{name}] boot reached Finder without {OS_MARKER}")
        log(f"[{name}] Finder settled")

        if wait_for_mount:
            text, mounted = run_newworld.wait_for_text(
                boot_log, "[DISK-CLASSIC] MOUNTED", 150.0, proc)
            if mounted is None:
                # Not a hang: read the log so the caller can tell "never installed" from
                # "installed and never mounted".
                log(f"[{name}] no MOUNTED line within the window")
            else:
                log(f"[{name}] volume mounted; dwelling {dwell_seconds}s for the "
                    "Finder to build its Desktop database")
                deadline = time.monotonic() + dwell_seconds
                while time.monotonic() < deadline and proc.poll() is None:
                    time.sleep(1.0)
                capture_desktop(run_dir, arm_dir / "desktop.png")
        else:
            # The OFF control still needs a comparable dwell: an absence measured over a
            # shorter window than the treatment arm is not a comparable absence.
            deadline = time.monotonic() + dwell_seconds
            while time.monotonic() < deadline and proc.poll() is None:
                time.sleep(1.0)
    finally:
        ended = stop_run(proc, run_dir, clean=True)

    if run_dir is None:
        raise Inconclusive(f"[{name}] no run directory; nothing was measured")
    text = (run_dir / "boot.log").read_text(errors="replace")
    fast_path.receipts(text, runner=f"hle-disk ({name})")
    for artefact in ("boot.log", "prefs", "launch"):
        source = run_dir / artefact
        if source.exists():
            shutil.copy2(source, arm_dir / artefact)

    fatals = hle_disk.fatal_count(text)
    if fatals:
        raise Inconclusive(
            f"[{name}] boot hit {fatals} '{hle_disk.FATAL_MARKER}' -- a pre-S2b abort. "
            "This run proves nothing; re-run.")
    log(f"[{name}] EXC-NK FATAL count = 0; ended {ended}")
    # Both arms end with a guest Shut Down; a volume that leaves Mac OS unable to
    # power down is a product failure. Before #2298 this gate ignored how the run
    # ended and printed PASS over a host SIGSEGV in the Shut Down dialog.
    shutdown_fault = hle_disk.shutdown_problem(ended, text)
    if shutdown_fault is not None:
        raise GateFailure(f"[{name}] the guest did not shut down cleanly ({shutdown_fault})")
    log(f"[{name}] authentic guest POWERDOWN and [DUMP-DONE] receipts present")
    return text, run_dir, ended


# --------------------------------------------------------------------------- assertions


def assert_off_arm_is_inert(text: str, env: dict[str, str],
                            fixture: Path) -> dict[str, object]:
    """The OFF arm emitted nothing -- AND was a real control while doing so.

    THE TRAP THIS GUARDS (#1012). This arm's whole assertion is an ABSENCE, so it stays
    green for any reason at all that produces silence. When `NS_M18_DISK_CLASSIC` flipped
    to default ON, the arm was passing an EMPTY environment: it would have gone on passing
    while measuring nothing, because a default-ON boot with no image is inert for want of
    an image, not for want of the flag.

    So the arm's own preconditions are asserted here rather than trusted from the call
    site: the opt-out must be explicit, and there must be an image present that the ON arm
    proves does cause an install. Silence only means something when something was asked
    for and refused.
    """
    if env.get("NS_M18_DISK_CLASSIC") != "0":
        raise Inconclusive(
            "the OFF arm did not set NS_M18_DISK_CLASSIC=0 "
            f"(env={env!r}). Since #1012 the default is ON, so an unset flag makes this "
            "arm measure nothing while still passing")
    if env.get("NS_M18_DISK_CLASSIC_IMAGE") != str(fixture):
        raise Inconclusive(
            "the OFF arm did not supply the fixture image "
            f"(env={env!r}). Without something to present, silence is explained by having "
            "nothing to do and says nothing about the opt-out")
    report = hle_disk.parse(text)
    if report.touched_anything:
        raise GateFailure(
            "flag OFF, but the HLE .Disk feature emitted output: "
            f"image={report.armed_image!r} attached={report.attached_path!r} "
            f"queues={sorted(report.drives)} extfs={report.extfs}")
    return {"emitted_nothing": True, "reached_finder": READY_MARKER in text,
            "opted_out_explicitly": True, "image_was_present": True}


def assert_on_arm(text: str, fixture: Path, extfs_root: Path) -> dict[str, object]:
    report = hle_disk.parse(text)
    if report.armed_image is None:
        raise GateFailure("flag ON, but the install site never armed -- check the gate name")
    if report.attached_path != str(fixture):
        raise GateFailure(f"attached {report.attached_path!r}, expected {str(fixture)!r}")
    if report.open_refnum_mismatch:
        # Name the actual fault. Without this the next reader gets "never installed" and
        # goes looking at the install path, when Open resolved '.Disk' to somebody else.
        raise GateFailure(
            "Open('.Disk') resolved by NAME to a unit other than the one we installed, so "
            f"the installer aborted (it answered refnum={report.open_refnum}). Another "
            "driver owns that name on this profile -- this is name resolution, not mounting")
    if not report.installed:
        raise GateFailure("the driver never reported a completed install")

    ours = report.complete_refnum

    # 1. Requirement 3: its own refnum, not the one ExtFS stamps on its DQE.
    if ours == -63:
        raise GateFailure("the driver installed at DiskRefNum (-63) -- the exact unit "
                          "ExtFS's DQE label points at; the collision was not removed")
    if report.open_refnum != ours or report.open_result != 0:
        raise GateFailure(f"Open('.Disk') answered refnum={report.open_refnum} "
                          f"result={report.open_result}, expected {ours} and 0")

    # 2. Apple's stack undisturbed. Compare the same walk before and after.
    for later in ("post-install", "post-mount"):
        if later not in report.drives:
            raise GateFailure(f"no '{later}' drive-queue dump; cannot compare")
        if report.entries_excluding("pre-install", ours) != report.entries_excluding(later, ours):
            raise GateFailure(
                "the drive queue changed for entries this driver does not own:\n"
                f"  pre-install: {report.entries_excluding('pre-install', ours)}\n"
                f"  {later}: {report.entries_excluding(later, ours)}")
        if report.volumes_excluding("pre-install", ours) != report.volumes_excluding(later, ours):
            raise GateFailure(
                "the volume queue changed for volumes this driver does not own:\n"
                f"  pre-install: {report.volumes_excluding('pre-install', ours)}\n"
                f"  {later}: {report.volumes_excluding(later, ours)}")
    added = [e for e in report.drives["post-install"] if e.refnum == ours]
    if len(added) != 1:
        raise GateFailure(f"expected exactly one new drive-queue entry, saw {added}")

    # 3. The guest mounted it, by its own accRun.
    if not report.mounted:
        raise GateFailure("the volume never mounted "
                          + ("(driver reported NOT MOUNTED)" if report.not_mounted
                             else "(no MOUNTED line at all)"))
    if report.mounted_name != VOLUME_NAME:
        raise GateFailure(f"mounted volume is named {report.mounted_name!r}, "
                          f"expected {VOLUME_NAME!r}")

    # 4. The icon exists. DiskControl(22) hands the Finder THIS pointer; it was NULL
    #    before #1010 because PatchROM only publishes it inside `if (sony_offset)`.
    if not report.complete_icon_addr:
        raise GateFailure("DiskIconAddr is 0 -- the volume mounts with an empty icon box")

    # 5. Desktop DB / DF, by raw catalog-key search (machfs would print a false zero).
    desktop = hfs_catalog.desktop_database(fixture)
    log(f"  {desktop.describe()}")
    if not desktop.present:
        raise GateFailure(
            "the guest did not build a Desktop database on the volume: "
            f"{desktop.describe()} (the detector was proven to fire on a control image)")

    # 6. ExtFS I/O either side of the install. The pre-install pass is the control.
    if report.extfs.get("pre-install") != "PASS":
        raise Inconclusive(
            f"the ExtFS positive control did not pass ({report.extfs}); a post-install "
            "result would be uninterpretable")
    if report.extfs.get("post-install") != "PASS":
        raise GateFailure(f"ExtFS I/O failed AFTER the install: {report.extfs}")
    host_files = sorted(p.name for p in extfs_root.glob("ns1010-extfs-*.txt"))
    if len(host_files) != 2:
        raise GateFailure(
            "the guest reported two ExtFS writes but the host shared folder holds "
            f"{host_files} -- the bytes never reached the host")

    if report.cannot_measure:
        log(f"  NOTE: {len(report.cannot_measure)} 'CANNOT MEASURE' line(s) in this run")

    return {
        "refnum": ours,
        "unit": report.chosen_unit,
        "icon_addr": f"0x{report.complete_icon_addr:08x}",
        "mounted_drive": report.mounted_drive,
        "mounted_name": report.mounted_name,
        "desktop_db": desktop.desktop_db,
        "desktop_df": desktop.desktop_df,
        "extfs": report.extfs,
        "extfs_host_files": host_files,
        "apple_drive_queue": [e.__dict__ for e in report.entries_excluding("post-mount", ours)],
        "cannot_measure": report.cannot_measure,
    }


# --------------------------------------------------------------------------- main


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    # Default: a UNIQUE per-run dir under --artifact-root, so two runs in two boot
    # slots never share a path (the old fixed dir was rmtree'd at startup, forcing
    # gates to hand-serialize). Pass --artifact-dir to pin an EXACT dir (legacy:
    # rmtree'd, no auto-clean) for a single stable location.
    parser.add_argument("--artifact-root", type=Path, default=ARTIFACT_ROOT,
                        help=f"stable parent for per-run artifact dirs (default "
                             f"{ARTIFACT_ROOT}); the age reaper sweeps orphans here")
    parser.add_argument("--artifact-dir", type=Path, default=None,
                        help="pin an EXACT artifact dir (legacy: rmtree'd at start, "
                             "no auto-clean). Default: a unique per-run dir under "
                             "--artifact-root so gates run in parallel across slots")
    parser.add_argument("--binary", type=Path,
                        default=REPO / "SheepShaver/src/Unix/SheepShaver")
    parser.add_argument("--timeout", type=int, default=330)
    parser.add_argument("--settle", type=int, default=10,
                        help="seconds the emulator waits after the guest has a mounted "
                             "volume before installing")
    parser.add_argument("--dwell", type=int, default=60,
                        help="seconds to let the Finder work on the new volume")
    parser.add_argument("--only", choices=("on", "off"), default=None)
    args = parser.parse_args()

    pinned_dir = args.artifact_dir is not None
    if pinned_dir:
        artifact_root = None
        artifact_dir = disk.reset_pinned_dir(args.artifact_dir)
    else:
        artifact_root = args.artifact_root.resolve()
        reaped = disk.prune_orphan_artifact_dirs(artifact_root, ARTIFACT_MAX_AGE_HOURS)
        if reaped:
            log(f"reaped {reaped} orphaned run dir(s) older than "
                f"{ARTIFACT_MAX_AGE_HOURS:g}h under {artifact_root}")
        artifact_dir = disk.allocate_artifact_dir(artifact_root, "hle")
    log(f"artifact dir: {artifact_dir}")
    result: dict[str, object] = {"schema_version": 1, "verdict": "INCONCLUSIVE"}

    try:
        if not args.binary.exists():
            raise Inconclusive(f"no emulator binary at {args.binary}; run `make build`")

        log("== instrument control: does the Desktop DB detector fire? ==")
        result["instrument_control"] = instrument_positive_control()

        extfs_root = artifact_dir / "shared"
        extfs_root.mkdir()
        prefs = artifact_dir / "hle-disk.prefs"
        prefs.write_text(PREFS_TEMPLATE.read_text().replace("{extfs_root}", str(extfs_root)))

        fixture = artifact_dir / "ns1010-hle.img"
        build_fixture(fixture)
        before = hfs_catalog.desktop_database(fixture)
        log(f"== fixture built: {before.describe()} ==")
        if before.present:
            raise Inconclusive("the fixture already carries a Desktop database; a "
                               "post-boot count would not be a change this run caused")
        result["fixture_before"] = {"desktop_db": before.desktop_db,
                                    "desktop_df": before.desktop_df}

        if args.only != "on":
            log("== ARM OFF (explicit opt-out, image present): the feature must be "
                "completely inert ==")
            # Explicit 0, and an image to present, so this measures the OPT-OUT rather
            # than the absence of anything to do -- see the module docstring.
            off_env = {"NS_M18_DISK_CLASSIC": "0",
                       "NS_M18_DISK_CLASSIC_IMAGE": str(fixture)}
            off_text, _off_dir, _ = run_arm(
                "off", off_env,
                prefs, artifact_dir, args.timeout, args.binary,
                wait_for_mount=False, dwell_seconds=args.dwell)
            result["off"] = assert_off_arm_is_inert(off_text, off_env, fixture)
            after_off = hfs_catalog.desktop_database(fixture)
            if (after_off.desktop_db, after_off.desktop_df) != (before.desktop_db,
                                                                before.desktop_df):
                raise GateFailure("the flag-OFF boot touched the fixture image")
            log("   OFF arm: no [DISK-CLASSIC] output, fixture untouched")

        if args.only != "off":
            log("== ARM ON: install, mount, Desktop DB, icon, ExtFS ==")
            on_text, on_dir, ended = run_arm(
                "on",
                {"NS_M18_DISK_CLASSIC": "1",
                 "NS_M18_DISK_CLASSIC_IMAGE": str(fixture),
                 "NS_M18_DISK_CLASSIC_DELAY": str(args.settle),
                 "NS_M18_DISK_CLASSIC_EXTFS_PROBE": "1"},
                prefs, artifact_dir, args.timeout, args.binary,
                wait_for_mount=True, dwell_seconds=args.dwell)
            result["on"] = assert_on_arm(on_text, fixture, extfs_root)
            result["on"]["ended"] = ended
            result["on"]["run_dir"] = str(on_dir)

        result["verdict"] = "PASS"
        log("\nPASS: the HLE .Disk driver presented a writable volume the guest mounted, "
            "iconed, and built a Desktop database on -- with ExtFS I/O intact and Apple's "
            "drive queue unchanged.")
        return 0
    except GateFailure as exc:
        result["verdict"] = "FAIL"
        result["reason"] = str(exc)
        log(f"\nFAIL: {exc}")
        return 1
    except Inconclusive as exc:
        result["verdict"] = "INCONCLUSIVE"
        result["reason"] = str(exc)
        log(f"\nINCONCLUSIVE: {exc}")
        return 4
    finally:
        (artifact_dir / "result.json").write_text(
            json.dumps(result, indent=2, sort_keys=True, default=str) + "\n")
        log(f"artifacts: {artifact_dir}")
        # Reclaim the per-run dir on success; keep it on any non-PASS verdict or when
        # NS_E2E_KEEP_ARTIFACTS is set, so a failure's logs survive. A pinned
        # --artifact-dir is never auto-cleaned.
        if artifact_root is not None:
            keep = disk.keep_artifacts_requested() or result["verdict"] != "PASS"
            if keep:
                log(f"keeping artifacts (verdict={result['verdict']}, "
                    f"NS_E2E_KEEP_ARTIFACTS={os.environ.get('NS_E2E_KEEP_ARTIFACTS', '')!r})")
            elif disk.cleanup_artifact_dir(artifact_dir, artifact_root):
                log(f"cleaned up per-run artifact dir {artifact_dir}")


if __name__ == "__main__":
    sys.exit(main())
