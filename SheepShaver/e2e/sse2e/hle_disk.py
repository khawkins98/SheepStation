"""Read what the #1010 HLE `.Disk` install actually did out of a boot log.

Every field here corresponds to a line the emulator prints at the site that did
the work (`[DISK-CLASSIC]`, `SheepShaver/src/rom_patches.cpp` and
`shared/disk.cpp`). Nothing is inferred from absence: a value that was never
printed stays `None`, and the gate distinguishes "not printed" from "printed as
zero" itself.
"""
from __future__ import annotations

import re
from dataclasses import dataclass, field

TAG = "[DISK-CLASSIC]"
EXTFS_TAG = "[DISK-CLASSIC-EXTFS]"

# A pre-S2b abort produces a plausible-looking but meaningless run; roughly 1 boot
# in 3. Every result must be checked against this before it is read.
FATAL_MARKER = "EXC-NK] FATAL"

# Tag prefix of the ExtFS unit-62 feature's snapshots, which share the [DISK-CLASSIC] dumper.
FOREIGN_TAG_PREFIX = "unit62-"

_ARMED = re.compile(r"\[DISK-CLASSIC\] armed image='(?P<image>[^']*)' (?P<mode>\S+) "
                    r"settle=(?P<settle>\d+)s")
_REFNUM = re.compile(r"\[DISK-CLASSIC\] refnum: unit (?P<unit>\d+) is free -> "
                     r"refnum (?P<refnum>-?\d+)")
_ATTACHED = re.compile(r"\[DISK-CLASSIC\] attached '(?P<path>[^']*)'")
_ICON = re.compile(r"\[DISK-CLASSIC\] DiskIconAddr relocated to guest RAM 0x(?P<addr>[0-9a-f]+)")
_COMPLETE = re.compile(r"\[DISK-CLASSIC\] install COMPLETE stub=0x(?P<stub>[0-9a-f]+) "
                       r"refnum=(?P<refnum>-?\d+) DiskIconAddr=0x(?P<icon>[0-9a-f]+)")
_MOUNTED = re.compile(r"\[DISK-CLASSIC\] MOUNTED drive=(?P<drive>-?\d+) "
                      r"refnum=(?P<refnum>-?\d+) name='(?P<name>[^']*)'")
_OPEN = re.compile(r"\[DISK-CLASSIC\] post-Open .*ioResult=(?P<result>-?\d+) "
                   r"ioRefNum=(?P<refnum>-?\d+)")
_DQE = re.compile(r"\[DISK-CLASSIC\] (?P<tag>\S+) dqe#\d+ drive=(?P<drive>-?\d+) "
                  r"refnum=(?P<refnum>-?\d+) inPlace=(?P<in_place>-?\d+) "
                  r"blocks=(?P<blocks>\d+)")
_VCB = re.compile(r"\[DISK-CLASSIC\] (?P<tag>\S+) vcb#\d+ drive=(?P<drive>-?\d+) "
                  r"refnum=(?P<refnum>-?\d+) sig=0x(?P<sig>[0-9a-f]+) name='(?P<name>[^']*)'")
_EXTFS = re.compile(r"\[DISK-CLASSIC-EXTFS\] (?P<tag>[\w-]+): (?P<verdict>PASS|FAIL|CANNOT MEASURE)")


def fatal_count(log: str) -> int:
    """Occurrences of the pre-S2b abort marker. Non-zero means the run proves nothing."""
    return log.count(FATAL_MARKER)


@dataclass(frozen=True)
class DriveEntry:
    drive: int
    refnum: int
    in_place: int
    blocks: int


@dataclass(frozen=True)
class VolumeEntry:
    drive: int
    refnum: int
    signature: int
    name: str


@dataclass
class InstallReport:
    armed_image: str | None = None
    settle_seconds: int | None = None
    chosen_unit: int | None = None
    chosen_refnum: int | None = None
    attached_path: str | None = None
    icon_addr: int | None = None
    open_result: int | None = None
    open_refnum: int | None = None
    complete_refnum: int | None = None
    complete_icon_addr: int | None = None
    mounted_drive: int | None = None
    mounted_refnum: int | None = None
    mounted_name: str | None = None
    not_mounted: bool = False
    # Open('.Disk') resolved by NAME to a unit other than the one we installed, so the
    # installer aborted. Kept as its own field because the alternative reading -- "installed
    # but never mounted" -- points at the mount path, and this fault is in name resolution.
    open_refnum_mismatch: bool = False
    drives: dict[str, list[DriveEntry]] = field(default_factory=dict)
    volumes: dict[str, list[VolumeEntry]] = field(default_factory=dict)
    extfs: dict[str, str] = field(default_factory=dict)
    cannot_measure: list[str] = field(default_factory=list)

    @property
    def touched_anything(self) -> bool:
        """True if the feature emitted ANY output — the flag-OFF control's assertion.

        Queue snapshots and ExtFS probes tagged ``unit62-*`` are excluded. They are printed
        through the same ``[DISK-CLASSIC]`` dumper by the ExtFS unit-62 fix
        (``NS_EXTFS_DISK_UNIT62``, rom_patches.cpp), which is a separate feature and has been
        default-on since #2071. Counting them made the HLE .Disk OFF arm fail on every VM-off
        boot (#2087). This exclusion does NOT let an HLE .Disk line through: armed/attached
        lines and every other tag still count.
        """
        def own(tags):
            return any(not tag.startswith(FOREIGN_TAG_PREFIX) for tag in tags)
        return (self.armed_image is not None or self.attached_path is not None
                or own(self.drives) or own(self.volumes) or own(self.extfs))

    @property
    def installed(self) -> bool:
        return self.complete_refnum is not None

    @property
    def mounted(self) -> bool:
        return self.mounted_refnum is not None

    def entries_excluding(self, tag: str, refnum: int) -> list[DriveEntry]:
        """Drive-queue entries at `tag` that are NOT owned by `refnum`.

        Used to show Apple's stack is undisturbed: the same list must appear
        before and after the install.
        """
        return [e for e in self.drives.get(tag, []) if e.refnum != refnum]

    def volumes_excluding(self, tag: str, refnum: int) -> list[VolumeEntry]:
        return [v for v in self.volumes.get(tag, []) if v.refnum != refnum]


POWERDOWN_RECEIPT = "[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete."
DUMP_DONE_RECEIPT = "[DUMP-DONE]"
HOST_FAULT_RE = re.compile(r"^(SIGSEGV|SIGBUS|SIGILL|SIGABRT)\b", re.MULTILINE)


def shutdown_receipts(log_text: str) -> dict[str, bool]:
    """In-band shutdown receipts from this run's own boot.log."""
    return {"powerdown": POWERDOWN_RECEIPT in log_text,
            "dump_done": DUMP_DONE_RECEIPT in log_text,
            "host_fault": HOST_FAULT_RE.search(log_text) is not None}


def shutdown_problem(ended: str, log_text: str | None) -> str | None:
    """Why a run's shutdown is not authenticated, or None if it is.

    A runner's `stop_run` reports "guest-shutdown" as soon as SIGUSR1 was delivered
    and the process exited within its wait. That alone says nothing about HOW it
    exited: on 2026-10-02 (#2298) an e2e-hle-disk run and an e2e-writable-volumes
    run whose emulator died of a host SIGSEGV in the Shut Down dialog both came back
    "guest-shutdown". So also require the guest's own POWERDOWN and the atexit
    [DUMP-DONE] receipts, and no host fault line. A missing boot.log is unmeasured
    shutdown, which cannot certify a PASS.
    """
    if ended != "guest-shutdown":
        return ended
    if log_text is None:
        return "no boot.log to authenticate shutdown"
    receipts = shutdown_receipts(log_text)
    if receipts["host_fault"]:
        return "host fault during the run"
    if not receipts["powerdown"]:
        return "no authentic guest POWERDOWN receipt"
    if not receipts["dump_done"]:
        return "no [DUMP-DONE] receipt"
    return None


def parse(log: str) -> InstallReport:
    report = InstallReport()
    for line in log.splitlines():
        if EXTFS_TAG in line:
            match = _EXTFS.search(line)
            if match:
                report.extfs[match.group("tag")] = match.group("verdict")
            continue
        if TAG not in line:
            continue
        if "CANNOT MEASURE" in line:
            report.cannot_measure.append(line.strip())
        if "ABORTING the install" in line:
            report.open_refnum_mismatch = True
        if (match := _ARMED.search(line)):
            report.armed_image = match.group("image")
            report.settle_seconds = int(match.group("settle"))
        elif (match := _REFNUM.search(line)):
            report.chosen_unit = int(match.group("unit"))
            report.chosen_refnum = int(match.group("refnum"))
        elif (match := _ATTACHED.search(line)):
            report.attached_path = match.group("path")
        elif (match := _ICON.search(line)):
            report.icon_addr = int(match.group("addr"), 16)
        elif (match := _OPEN.search(line)):
            report.open_result = int(match.group("result"))
            report.open_refnum = int(match.group("refnum"))
        elif (match := _COMPLETE.search(line)):
            report.complete_refnum = int(match.group("refnum"))
            report.complete_icon_addr = int(match.group("icon"), 16)
        elif (match := _MOUNTED.search(line)):
            report.mounted_drive = int(match.group("drive"))
            report.mounted_refnum = int(match.group("refnum"))
            report.mounted_name = match.group("name")
        elif "NOT MOUNTED" in line:
            report.not_mounted = True
        elif (match := _DQE.search(line)):
            report.drives.setdefault(match.group("tag"), []).append(DriveEntry(
                drive=int(match.group("drive")), refnum=int(match.group("refnum")),
                in_place=int(match.group("in_place")), blocks=int(match.group("blocks"))))
        elif (match := _VCB.search(line)):
            report.volumes.setdefault(match.group("tag"), []).append(VolumeEntry(
                drive=int(match.group("drive")), refnum=int(match.group("refnum")),
                signature=int(match.group("sig"), 16), name=match.group("name")))
    return report
