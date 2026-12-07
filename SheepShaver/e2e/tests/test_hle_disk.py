"""Offline coverage for the #1010 HLE .Disk boot-log reader."""
from __future__ import annotations

from pathlib import Path

import pytest

from sse2e import hle_disk


ON_ARM_LOG = """\
[ROMPATCH] SKIP InstallDrivers on NewWorld
[DISK-CLASSIC] armed image='/tmp/ns1010.img' read-write settle=15s extfs_probe=1 (idle-seam install, #1010)
[DISK-CLASSIC] guest has 2 mounted HFS volume(s); settling 15s before install
[DISK-CLASSIC] pre-install dqe#0 drive=8 refnum=-54 inPlace=8 blocks=1309744
[DISK-CLASSIC] pre-install dqe#1 drive=1 refnum=-63 inPlace=8 blocks=65535
[DISK-CLASSIC] pre-install vcb#0 drive=8 refnum=-54 sig=0x4244 name='Mac OS 9.2.1'
[DISK-CLASSIC] pre-install vcb#1 drive=1 refnum=-63 sig=0x4244 name='Unix'
[DISK-CLASSIC-EXTFS] pre-install: PASS wrote 30 bytes to 'Unix:ns1010-extfs-pre-install.txt' (create=0 open=0 write=0 close=0 fileRef=-5)
[DISK-CLASSIC] attached '/tmp/ns1010.img' (requested read-write, effective read-write); drives=1
[DISK-CLASSIC] refnum: unit 63 is free -> refnum -64 (UTableBase=0x1096e660 UnitNtryCnt=64, unit 62 reserved for the ExtFS DQE label)
[DISK-CLASSIC] relocated .Disk stub to guest RAM 0x109ab6f0 (86 bytes)
[DISK-CLASSIC] DiskIconAddr relocated to guest RAM 0x109af1c0 (258 bytes)
[DISK-CLASSIC] installed: refnum=-64 unit=63 unitHandle=10001908 dce=109ab890 driver=109ab6f0
[DISK-CLASSIC] post-Open d0=00000000 ioResult=0 ioRefNum=-64 DrvQ[0x308]=00001018 [0x30a]=10189b96 BootDrive[0x210]=8023
[DISK-CLASSIC] install COMPLETE stub=0x109ab6f0 refnum=-64 DiskIconAddr=0x109af1c0
[DISK-CLASSIC] post-install dqe#0 drive=8 refnum=-54 inPlace=8 blocks=1309744
[DISK-CLASSIC] post-install dqe#1 drive=1 refnum=-63 inPlace=8 blocks=65535
[DISK-CLASSIC] post-install dqe#2 drive=2 refnum=-64 inPlace=8 blocks=32768
[DISK-CLASSIC] post-install vcb#0 drive=8 refnum=-54 sig=0x4244 name='Mac OS 9.2.1'
[DISK-CLASSIC] post-install vcb#1 drive=1 refnum=-63 sig=0x4244 name='Unix'
[DISK-CLASSIC-EXTFS] post-install: PASS wrote 31 bytes to 'Unix:ns1010-extfs-post-install.txt' (create=0 open=0 write=0 close=0 fileRef=-5)
[DISK-CLASSIC] MOUNTED drive=2 refnum=-64 name='NS1010'
[DISK-CLASSIC] post-mount dqe#0 drive=8 refnum=-54 inPlace=8 blocks=1309744
[DISK-CLASSIC] post-mount dqe#1 drive=1 refnum=-63 inPlace=8 blocks=65535
[DISK-CLASSIC] post-mount dqe#2 drive=2 refnum=-64 inPlace=8 blocks=32768
[DISK-CLASSIC] post-mount vcb#0 drive=8 refnum=-54 sig=0x4244 name='Mac OS 9.2.1'
[DISK-CLASSIC] post-mount vcb#1 drive=1 refnum=-63 sig=0x4244 name='Unix'
[DISK-CLASSIC] post-mount vcb#2 drive=2 refnum=-64 sig=0x4244 name='NS1010'
[READY] desktop settled
"""

OFF_ARM_LOG = """\
[ROMPATCH] SKIP InstallDrivers on NewWorld
[DISK] NewWorld diskEvt drive=8 refnum=-54 result=0 attempt=1/5 (#332)
[READY] desktop settled
"""


def test_flag_off_control_reads_as_completely_inert():
    report = hle_disk.parse(OFF_ARM_LOG)
    assert not report.touched_anything
    assert not report.installed
    assert not report.mounted
    assert report.extfs == {}


def test_on_arm_install_fields():
    report = hle_disk.parse(ON_ARM_LOG)
    assert report.armed_image == "/tmp/ns1010.img"
    assert report.settle_seconds == 15
    assert report.attached_path == "/tmp/ns1010.img"
    assert (report.chosen_unit, report.chosen_refnum) == (63, -64)
    assert report.open_result == 0
    assert report.open_refnum == -64
    assert report.installed and report.complete_refnum == -64
    assert report.icon_addr == 0x109AF1C0
    assert report.complete_icon_addr == 0x109AF1C0
    assert not report.not_mounted


def test_refnum_is_never_the_one_extfs_stamps_on_its_dqe():
    report = hle_disk.parse(ON_ARM_LOG)
    # -63 is DiskRefNum. ExtFS's own DQE carries it (see pre-install dqe#1), which is
    # exactly why the driver must not be installed there.
    assert report.chosen_refnum != -63
    extfs_dqes = [e for e in report.drives["pre-install"] if e.refnum == -63]
    assert extfs_dqes, "the fixture must contain the ExtFS DQE this requirement is about"


def test_mount_is_reported_with_its_drive_and_volume_name():
    report = hle_disk.parse(ON_ARM_LOG)
    assert report.mounted
    assert (report.mounted_drive, report.mounted_refnum) == (2, -64)
    assert report.mounted_name == "NS1010"


def test_apple_queues_are_unchanged_across_the_install():
    report = hle_disk.parse(ON_ARM_LOG)
    ours = report.complete_refnum
    assert (report.entries_excluding("pre-install", ours)
            == report.entries_excluding("post-install", ours)
            == report.entries_excluding("post-mount", ours))
    assert (report.volumes_excluding("pre-install", ours)
            == report.volumes_excluding("post-install", ours)
            == report.volumes_excluding("post-mount", ours))
    # ...and OUR entry really is the only thing that appeared.
    assert len(report.drives["post-install"]) == len(report.drives["pre-install"]) + 1


def test_a_disturbed_apple_queue_is_detected():
    # Negative control for the comparison above: if it cannot fail, it proves nothing.
    tampered = ON_ARM_LOG.replace(
        "[DISK-CLASSIC] post-install dqe#0 drive=8 refnum=-54 inPlace=8 blocks=1309744",
        "[DISK-CLASSIC] post-install dqe#0 drive=8 refnum=-54 inPlace=0 blocks=1309744")
    report = hle_disk.parse(tampered)
    assert (report.entries_excluding("pre-install", -64)
            != report.entries_excluding("post-install", -64))


def test_extfs_probe_runs_either_side_of_the_install():
    report = hle_disk.parse(ON_ARM_LOG)
    # The pre-install pass is the positive control: without it a post-install PASS
    # could not be distinguished from an ExtFS that was fine because it was never used.
    assert report.extfs == {"pre-install": "PASS", "post-install": "PASS"}


def test_extfs_failure_after_the_install_is_visible():
    broken = ON_ARM_LOG.replace(
        "[DISK-CLASSIC-EXTFS] post-install: PASS wrote 31",
        "[DISK-CLASSIC-EXTFS] post-install: FAIL Open('Unix:x') err=-35 was 31")
    report = hle_disk.parse(broken)
    assert report.extfs["pre-install"] == "PASS"
    assert report.extfs["post-install"] == "FAIL"


def test_cannot_measure_lines_are_collected_not_silently_dropped():
    log = ON_ARM_LOG.replace(
        "[DISK-CLASSIC] pre-install vcb#0 drive=8 refnum=-54 sig=0x4244 name='Mac OS 9.2.1'",
        "[DISK-CLASSIC] pre-install VCBQ CANNOT MEASURE (head=0x00000000)")
    report = hle_disk.parse(log)
    assert len(report.cannot_measure) == 1
    assert "VCBQ CANNOT MEASURE" in report.cannot_measure[0]


def test_not_mounted_is_distinct_from_never_installed():
    log = ON_ARM_LOG.replace(
        "[DISK-CLASSIC] MOUNTED drive=2 refnum=-64 name='NS1010'",
        "[DISK-CLASSIC] NOT MOUNTED: no VCB carries refnum -64 after 60s")
    report = hle_disk.parse(log)
    assert report.installed
    assert not report.mounted
    assert report.not_mounted


# The emulator aborts the install when Open('.Disk') resolves by NAME to a unit other than
# the one we claimed. That branch is UNREACHABLE on this profile -- nothing else installs a
# `.Disk` -- so no boot exercises it. These tests pin the seam instead: the contract is that
# a name-resolution fault reads AS a name-resolution fault, and never as a failed mount.
MISMATCH_LOG = """\
[DISK-CLASSIC] armed image='/tmp/ns1010.img' read-write settle=15s extfs_probe=0 (idle-seam install, #1010)
[DISK-CLASSIC] guest has 2 mounted HFS volume(s); settling 15s before install
[DISK-CLASSIC] pre-install dqe#0 drive=8 refnum=-54 inPlace=8 blocks=1309744
[DISK-CLASSIC] pre-install vcb#0 drive=8 refnum=-54 sig=0x4244 name='Mac OS 9.2.1'
[DISK-CLASSIC] attached '/tmp/ns1010.img' (requested read-write, effective read-write); drives=1
[DISK-CLASSIC] refnum: unit 95 is free -> refnum -96 (UTableBase=0x1096e660 UnitNtryCnt=96, unit 62 reserved for the ExtFS DQE label)
[DISK-CLASSIC] installed: refnum=-96 unit=95 unitHandle=10001908 dce=1097ebf0 driver=109ab600
[DISK-CLASSIC] post-Open d0=00000000 ioResult=0 ioRefNum=-70 DrvQ[0x308]=00001018 [0x30a]=10189b96 BootDrive[0x210]=8023
[DISK-CLASSIC] Open resolved '.Disk' to refnum -70, not the unit -96 we installed - drive-queue labelling is NOT the unit we own; ABORTING the install. Resolved unit 69 dCtlDriver=0x10777000 (ours=0x109ab600, a DIFFERENT driver); unit 95 keeps an installed-but-unopened DCE
[DISK-CLASSIC] install FAILED - see the reason above
[READY] desktop settled
"""


def test_open_refnum_mismatch_aborts_instead_of_reporting_success():
    report = hle_disk.parse(MISMATCH_LOG)
    assert report.open_refnum_mismatch
    assert not report.installed, "an aborted install must never read as a completed one"
    assert report.open_refnum == -70 and report.chosen_refnum == -96


def test_open_refnum_mismatch_is_never_diagnosed_as_a_failed_mount():
    # The point of failing hard: warn-and-continue would leave the observer hunting a VCB
    # carrying -96 while the DQE carries -70, and report NOT MOUNTED after 60s for a volume
    # that may have mounted fine -- sending the reader to the wrong subsystem.
    report = hle_disk.parse(MISMATCH_LOG)
    assert not report.not_mounted, "the run must not blame the mount path"
    assert not report.mounted


def test_gate_names_name_resolution_not_the_install_path():
    import run_hle_disk

    with pytest.raises(run_hle_disk.GateFailure) as caught:
        run_hle_disk.assert_on_arm(MISMATCH_LOG, Path("/tmp/ns1010.img"), Path("/tmp"))
    message = str(caught.value)
    assert "name resolution" in message and "-70" in message


def test_fatal_count_gates_every_result():
    assert hle_disk.fatal_count(ON_ARM_LOG) == 0
    aborted = ON_ARM_LOG + "[EXC-NK] FATAL: unhandled exception\n"
    assert hle_disk.fatal_count(aborted) == 1


# #2087: the ExtFS unit-62 fix (default-on since #2071) prints its own queue snapshots through
# the shared [DISK-CLASSIC] dumper. Those lines are not the HLE .Disk feature, so they must not
# fail the OFF control; an HLE .Disk snapshot beside them still must.
UNIT62_ONLY = """\
[DISK-CLASSIC] unit62-pre-install dqe#0 drive=8 refnum=-54 inPlace=8 blocks=1309744
[DISK-CLASSIC] unit62-pre-install vcb#0 drive=8 refnum=-54 sig=0x4244 name='Mac OS 9.2.1'
[DISK-CLASSIC] unit62-post-install dqe#0 drive=8 refnum=-54 inPlace=8 blocks=1309744
"""


def test_unit62_snapshots_do_not_count_as_hle_disk_output():
    assert not hle_disk.parse(UNIT62_ONLY).touched_anything


def test_hle_disk_snapshot_beside_unit62_still_counts():
    text = UNIT62_ONLY + "[DISK-CLASSIC] pre-install dqe#0 drive=8 refnum=-54 inPlace=8 blocks=1309744\n"
    assert hle_disk.parse(text).touched_anything


CLEAN_SHUTDOWN_LOG = (
    "[BOOT] host shutdown requested \u2014 ADB Power key down\n"
    "[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete.\n"
    "[DUMP-DONE] atexit dumps complete\n")


def test_clean_default_path_shutdown_is_authenticated():
    assert hle_disk.shutdown_problem("guest-shutdown", CLEAN_SHUTDOWN_LOG) is None


def test_host_sigsegv_during_shut_down_is_not_a_guest_shutdown():
    # Shape of the 2026-10-02 run: SIGUSR1 delivered, the process exited inside
    # the wait, so stop_run said "guest-shutdown" -- but it died of SIGSEGV
    # after the Shut Down dialog, with no POWERDOWN receipt.
    crashed = ("[BOOT] confirming stable Shut Down dialog (ADB Return, attempt 1)\n"
               "SIGSEGV\n  pc 0x127e78bd0\n  ea 0x440068060000\n"
               "[DUMP-DONE] atexit dumps complete\n")
    assert hle_disk.shutdown_problem("guest-shutdown", crashed) == "host fault during the run"
    assert hle_disk.shutdown_receipts(crashed) == {"powerdown": False, "dump_done": True,
                                          "host_fault": True}


def test_a_fault_line_beats_present_receipts():
    assert hle_disk.shutdown_problem("guest-shutdown",
                            "SIGBUS\n" + CLEAN_SHUTDOWN_LOG) == "host fault during the run"


def test_signal_name_inside_prose_is_not_a_fault_line():
    log = "[EXIT] note: SIGSEGV handler installed\n" + CLEAN_SHUTDOWN_LOG
    assert hle_disk.shutdown_problem("guest-shutdown", log) is None


def test_missing_receipts_or_log_are_not_authenticated():
    assert hle_disk.shutdown_problem("guest-shutdown", "[DUMP-DONE] x\n") == \
        "no authentic guest POWERDOWN receipt"
    assert hle_disk.shutdown_problem(
        "guest-shutdown",
        "[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete.\n") == \
        "no [DUMP-DONE] receipt"
    assert hle_disk.shutdown_problem("guest-shutdown", None) == "no boot.log to authenticate shutdown"


def test_non_guest_endings_report_themselves():
    assert hle_disk.shutdown_problem("guest-shutdown-timed-out", CLEAN_SHUTDOWN_LOG) == \
        "guest-shutdown-timed-out"
    assert hle_disk.shutdown_problem("not-started", None) == "not-started"
