"""Mac OS 9 scheduled Software Update: read it offline, recognise it at Shut Down (#3011).

WHY (technical): Mac OS 9.2.2 creates `System Folder:Preferences:Software Update Preferences` at
first boot with an enabled weekly schedule (resource 'scpp' 1756). From the scheduled weekday and
time onward, every boot launches the background-only "Software Update Scheduler" and then
"Software Update Engine" 20-40 s after the Finder (SUSPECTED, not traced: it waits on Apple's
retired update server). While it runs the guest abandons a confirmed Shut Down: the
dialog clears, the guest never powers off, and the harness force-quits after ~90 s. The guest
RTC is seeded from the host date, so this began on every binary at once (Saturday 2026-11-14
after 18:07 local on the productivity and import-source disks).
WHY (plain): a lane that boots one of those disks on its scheduled evening reported "Shut Down
failed" for a Mac OS feature, not an emulator fault, and agents lost hours treating it as a
regression.

Two halves, both pure and offline-testable:

* ``read_schedule`` / ``disable_schedule``: the 20-byte 'scpp' record, read from and (on a
  private per-run clone only) edited in an HFS+ image through the repo's read-only HFS+ reader
  (`tools/ns_hfs_disk_receipt.py`) for the byte location. The edit rewrites only the two-byte
  weekday mask inside the existing resource data: no size, allocation, catalog or resource-map
  change, so the volume structure is untouched. The returned receipt carries the before/after
  record bytes and the clone's sha256 of the 20 bytes, so a verdict line can name it.
* ``scan`` / ``stall_excuse``: from a boot log, whether the Engine was seen running and whether
  the Shut Down stalled with that signature. A stall with the signature becomes
  ``UNMEASURED(guest-software-update-running)``; one without it stays the lane's FAIL.

Record layout (read offline on 10 installed 9.2.2 disks, 2026-11-15; field meanings beyond the
weekday mask are SUSPECTED, not read from Apple's code):
  +0  u32  flags, 0x0000c000 on every disk seen
  +4  u16  weekday mask; on all 10 disks it equals 1 << (stamp's DateTimeRec.dayOfWeek, Sunday=1),
           so a default schedule sets exactly one of bits 1..7 (bit 7 = first boot on a Saturday)
  +6  DateTimeRec (year, month, day, hour, minute, second, dayOfWeek), the first-boot moment

Evidence levels for WHEN it fires (one pinned-clock boot per cell, #3011):
  VERIFIED cells: mask 0x0020 (Thursday first boot): fires Sat 18:30 and Sat 20:00 (twice), not
    Thu 20:00, Sat 18:00 or Sun 20:00. Mask 0x0040 (Friday first boot): fires Sun 20:00.
    Mask cleared: Sat 20:00 does not fire. Friday was never probed on the 0x0020 disk.
  INFERRED rule (fits every cell, not separately verified): the Scheduler reads bit k as weekday
    k mod 7 with Monday = 0, i.e. two weekdays after the first-boot weekday, from the first-boot
    time of day. For bits 1..4 and 7 (first boot Sun..Wed or Sat; bit 7 wraps to Monday) no disk
    has been booted at a firing time. ``fires_at``/``days`` encode this inferred rule and nothing
    more: no catch-up after a missed check, no completed-check bookkeeping, no other frequencies.

One implementation, two users (#3013): the harness imports this module, and SheepStation runs the
SAME file as a bundled script (`python3 -I guest_software_update.py read|disable --image PATH`,
see ``main`` below and tauri.conf.json's `launcher/SheepShaver/e2e/sse2e/` resource) to turn the
schedule off on a Mac it owns while that Mac is stopped and the app holds its storage lease. The
app never re-implements the byte layout, so the harness tests are the product edit's tests too.

What this does NOT establish:
* ``scan`` reads the emulator's `[APP] frontApp=` and `[POWER-RECEIPT] app=` lines. `[APP]` is
  debounced and samples the CURRENT process, so the Engine being seen is a positive observation
  and NOT being seen is not proof it was absent. That is why the missing signature leaves a
  stall FAIL (the conservative direction) instead of excusing it.
* It never scores PASS. Only the lane's own exit-code and POWERDOWN checks do.
* ``disable_schedule`` is validated only for the 'scpp' layout above and refuses anything else.
"""
from __future__ import annotations

import datetime as _dt
import hashlib
import json
import os
import re
import struct
import sys
from dataclasses import dataclass, field
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[2] / "tools"
PREFS_PATH = "/System Folder/Preferences/Software Update Preferences"
RESOURCE = (b"scpp", 1756)
RECORD_LEN = 20
# The only flags word seen on the 10 installed 9.2.2 disks read (2026-11-15). The EDIT refuses any
# other value: an unfamiliar flags word may mean a layout whose +4 is not the weekday mask, and a
# wrong two-byte write into someone's preferences is worse than leaving the schedule on. Reads do
# not refuse it (the harness only reports what it saw).
KNOWN_FLAGS = frozenset({0x0000C000})

ENGINE = "Software Update Engine"
SCHEDULER = "Software Update Scheduler"
UI_APP = "Software Update"          # the panel's foreground app; seen when a check ends (not proof)
OUTCOME = "UNMEASURED(guest-software-update-running)"
GREP = 'grep -a "Software Update Engine" boot.log'

READY_MARKER = "[READY] desktop settled"
REQUEST_MARKER = "[BOOT] host shutdown requested"
CLEARED_MARKER = "[BOOT] dialog cleared; awaiting guest OP_POWEROFF"
APP_RE = re.compile(r"\[APP\] frontApp='(?P<app>[^']*)' .*ticks=(?P<ticks>\d+)")
RECEIPT_APP_RE = re.compile(r"\[POWER-RECEIPT\] when=(?P<when>\S+) .* app='(?P<app>[^']*)'")

_WEEKDAYS = ("Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun")


class ScheduleError(RuntimeError):
    """The image has no readable 'scpp' 1756 record of the known layout."""


class ScheduleAbsent(ScheduleError):
    """No preferences file, or no 'scpp' 1756 in it: nothing is scheduled on this disk.

    ``token`` is the `absent(...)` detail for the verdict line. Such a disk cannot fire during
    the boot: Mac OS creates the record at that boot, scheduled two weekdays later (the rule
    above), so a lane may score the run normally and say `su_schedule=absent(...)`.
    """

    def __init__(self, message: str, token: str) -> None:
        super().__init__(message)
        self.token = token


# ---------------------------------------------------------------------------------------------
# offline schedule


@dataclass(frozen=True)
class Schedule:
    raw: bytes

    @property
    def flags(self) -> int:
        return struct.unpack(">I", self.raw[0:4])[0]

    @property
    def mask(self) -> int:
        return struct.unpack(">H", self.raw[4:6])[0]

    @property
    def stamp(self) -> _dt.datetime:
        y, mo, d, h, mi, s, _dow = struct.unpack(">7H", self.raw[6:20])
        return _dt.datetime(y, mo, d, h, mi, s)

    @property
    def days(self) -> list[str]:
        """Firing weekdays by the INFERRED rule: bit k is weekday k mod 7, Monday = 0."""
        return [_WEEKDAYS[d] for d in range(7)
                if any(self.mask & (1 << b) for b in range(8) if b % 7 == d)]

    def fires_at(self, when: _dt.datetime) -> bool:
        """The measured rule: a scheduled weekday at or after the stamp's time of day."""
        if not self.mask:
            return False
        stamp = self.stamp
        return _WEEKDAYS[when.weekday()] in self.days and when.time() >= stamp.time()

    def describe(self) -> str:
        days = ",".join(self.days) or "none"
        return f"weekly {days} from {self.stamp:%H:%M} (flags=0x{self.flags:08x} mask=0x{self.mask:04x})"


def parse_record(raw: bytes) -> Schedule:
    if len(raw) != RECORD_LEN:
        raise ScheduleError(f"'scpp' 1756 is {len(raw)} bytes, expected {RECORD_LEN}")
    sched = Schedule(bytes(raw))
    try:
        sched.stamp
    except ValueError as exc:
        raise ScheduleError(f"'scpp' 1756 stamp is not a date: {exc}") from None
    # Bits 0..7 are weekday bits (a Saturday first boot stores 1 << 7 = 0x0080). Anything above is
    # data we have never seen; refuse it rather than claim to know what clearing it means.
    if sched.mask & ~0xFF:
        raise ScheduleError(f"'scpp' 1756 weekday mask 0x{sched.mask:04x} has bits above 7")
    return sched


def _resource_offset(fork: bytes) -> tuple[int, int]:
    """(offset in the resource fork, length) of 'scpp' 1756's data, refusing a malformed map."""
    if len(fork) < 16:
        raise ScheduleError("resource fork shorter than its header")
    doff, moff, dlen, mlen = struct.unpack(">IIII", fork[:16])
    if moff + mlen > len(fork) or doff + dlen > len(fork) or mlen < 30:
        raise ScheduleError("resource map outside the fork")
    rmap = fork[moff:moff + mlen]
    tl_off = struct.unpack(">H", rmap[24:26])[0]
    types = rmap[tl_off:]
    count = struct.unpack(">H", types[:2])[0] + 1
    for k in range(count):
        rtype, n, ref = struct.unpack(">4sHH", types[2 + 8 * k:10 + 8 * k])
        if rtype != RESOURCE[0]:
            continue
        for j in range(n + 1):
            rid, _name, attrs = struct.unpack(">hHI", types[ref + 12 * j:ref + 12 * j + 8])
            if rid != RESOURCE[1]:
                continue
            at = doff + (attrs & 0xFFFFFF)
            length = struct.unpack(">I", fork[at:at + 4])[0]
            if at + 4 + length > doff + dlen:
                raise ScheduleError("'scpp' 1756 data outside the data area")
            return at + 4, length
    raise ScheduleAbsent("no 'scpp' 1756 resource (Software Update never configured on this disk)",
                         "no-scpp-record")


def _locate(image: Path):
    tools_dir = Path(__file__).resolve().parents[2] / "tools"
    for entry in (tools_dir / "core", tools_dir / "diagnostics", tools_dir):
        if str(entry) not in sys.path:
            sys.path.insert(0, str(entry))
    import ns_hfs_disk_receipt as hfs  # noqa: PLC0415

    try:
        reader = hfs.Reader(image)
    except (OSError, hfs.ReceiptError) as exc:
        raise ScheduleError(f"cannot open {image} as an HFS+ image: {exc}") from None
    try:
        raw, spans, _binding = _locate_reader(reader, hfs)
        return raw, spans
    finally:
        reader.close()


def _locate_reader(reader, hfs):
    """The existing parser, also used against the transaction's one held descriptor."""
    try:
        _p, volume, _r = hfs.select_volume(reader, hfs.parse_apm(reader))
    except hfs.ReceiptError as exc:
        raise ScheduleError(f"not a readable HFS+ image: {exc}") from None
    items = [i for i in volume.catalog_inventory() if i["path"] == PREFS_PATH]
    if len(items) != 1 or items[0]["type"] != "file":
        raise ScheduleAbsent(f"{PREFS_PATH!r} not found", "no-prefs-file")
    rf = items[0]["resourceFork"]
    if rf["extentCoverage"] != "full":
        raise ScheduleError("preferences resource fork needs extents-overflow records")
    fork_obj = hfs.Fork(rf["size"], rf["totalBlocks"],
                        [hfs.Extent(a, c) for a, c in rf["extents"]])
    fork = volume.read_fork(fork_obj, "Software Update Preferences resource fork")
    offset, length = _resource_offset(fork)
    spans = volume.fork_physical_spans(fork_obj, offset, offset + length, "scpp record")
    return fork[offset:offset + length], spans, {
            "volume": [volume.part_start, volume.part_count, volume.base, volume.block_size, volume.total_blocks],
            "cnid": items[0]["cnid"], "resource": ["scpp", 1756], "fork": rf, "spans": spans}

def read_schedule(image: Path) -> Schedule:
    raw, _spans = _locate(Path(image))
    return parse_record(raw)


def disable_schedule(clone: Path, *, source: Path | None = None) -> dict:
    """Clear the weekday mask in ``clone`` (a PRIVATE per-run copy) and return the receipt.

    Refuses to edit ``source`` itself: the canonical asset must never be written. The edit is
    two bytes inside existing resource data (offset +4 of the 20-byte record), located through
    the read-only HFS+ reader and written with one positioned write per physical span.
    Verified afterwards by re-reading the record through the same reader.
    """
    clone = Path(clone)
    if source is not None and Path(source).resolve() == clone.resolve():
        raise ScheduleError("refusing to edit the source image in place; edit a private clone")
    raw, spans = _locate(clone)
    before = parse_record(raw)
    if before.flags not in KNOWN_FLAGS:
        raise ScheduleError(f"'scpp' 1756 flags 0x{before.flags:08x} are not the known layout; "
                            "refusing to edit")
    after_raw = raw[:4] + b"\x00\x00" + raw[6:]
    # Byte-exact scope (#3013): write ONLY the record bytes whose value changes. parse_record
    # refuses mask bits above 7, so the mask's high byte (+4) is already 0 and only +5 changes:
    # one byte, which cannot tear. Each changed byte is mapped through the located physical spans.
    changed = [i for i in range(RECORD_LEN) if raw[i] != after_raw[i]]
    if changed:
        positions = _physical_positions(spans)
        if len(positions) != RECORD_LEN:
            raise ScheduleError("record spans do not cover exactly the 20-byte record")
        with open(clone, "r+b") as fh:
            for i in changed:
                fh.seek(positions[i])
                if fh.read(1) != raw[i:i + 1]:
                    raise ScheduleError("image byte at the record location is not the record; "
                                        "refusing to write")
                fh.seek(positions[i])
                fh.write(after_raw[i:i + 1])
            fh.flush()
            os.fsync(fh.fileno())
    after = read_schedule(clone)
    if after.raw != after_raw:
        raise ScheduleError("schedule edit did not read back")
    return receipt(before, after)


def _physical_positions(spans: list[dict]) -> list[int]:
    """Image offsets of each record byte, in record order, from the reader's physical spans."""
    out: list[int] = []
    for span in spans:
        out.extend(range(span["start"], span["end"]))
    return out


def apply_off(clone: Path, *, source: Path) -> dict:
    """The one `--guest-su-schedule off` step every lane uses (#3011).

    Returns the edit receipt, or an `absent` receipt when the disk has no schedule (that run is
    scored normally and labelled `su_schedule=absent(...)`). Any other ScheduleError (unreadable
    image, unknown record) propagates: the lane must refuse rather than claim the edit.
    """
    try:
        return disable_schedule(clone, source=source)
    except ScheduleAbsent as exc:
        return {"changed": False, "absent": exc.token, "reason": str(exc)}


def receipt(before: Schedule, after: Schedule) -> dict:
    return {
        "path": PREFS_PATH, "resource": "scpp 1756",
        "before": before.raw.hex(), "after": after.raw.hex(),
        "before_schedule": before.describe(), "after_schedule": after.describe(),
        "changed": before.raw != after.raw,
        # sha256 of the 20-byte record AFTER the edit (not of the image), first 16 hex digits.
        "after_sha256": hashlib.sha256(after.raw).hexdigest()[:16],
    }



def transaction(image: Path, action: str, plan: dict | None = None) -> dict:
    """One stopped/leased setting edit, bound to the same image fd and full record.

    The caller must durably save prepare's before-image BEFORE apply. Recovery never
    repeats a write: it only classifies before/after, syncing after before reporting it.
    This detects cooperative replacement; unrelated writers bypassing the lease are unsupported.
    """
    import stat
    if action not in ("prepare", "apply", "recover"):
        raise ScheduleError("unknown setting transaction action")
    if str(TOOLS) not in sys.path:
        sys.path.insert(0, str(TOOLS))
    import ns_hfs_disk_receipt as hfs
    image = Path(image)
    fd = os.open(image, (os.O_RDONLY if action == "prepare" else os.O_RDWR) | os.O_NOFOLLOW | os.O_NONBLOCK)
    with os.fdopen(fd, "rb" if action == "prepare" else "r+b", buffering=0) as fh:
        st = os.fstat(fh.fileno())
        if not stat.S_ISREG(st.st_mode):
            raise ScheduleError("setting image is not a regular file")
        def identity():
            now = os.stat(image, follow_symlinks=False)
            held = os.fstat(fh.fileno())
            if (now.st_dev, now.st_ino, now.st_size) != (held.st_dev, held.st_ino, held.st_size):
                raise ScheduleError("setting image path changed")
            return [held.st_dev, held.st_ino, held.st_size]
        # Reader's bounded read method is reused; no second path open or parser exists.
        reader = object.__new__(hfs.Reader)
        reader.path, reader.fp, reader.size = image, fh, st.st_size
        raw, spans, binding = _locate_reader(reader, hfs)
        binding["image"] = identity()
        before = parse_record(raw)
        if before.flags not in KNOWN_FLAGS:
            raise ScheduleError("setting flags are not the known layout")
        expected = raw[:4] + b"\0\0" + raw[6:]
        if action == "prepare":
            return {"plan": {"schema": 1, "binding": binding, **receipt(before, parse_record(expected))}}
        if not isinstance(plan, dict) or plan.get("schema") != 1 or plan.get("binding") != binding:
            raise ScheduleError("setting image or resource binding changed")
        original = bytes.fromhex(plan.get("before", ""))
        original_schedule = parse_record(original)
        expected = original[:4] + b"\0\0" + original[6:]
        if original_schedule.flags not in KNOWN_FLAGS or plan.get("after") != expected.hex():
            raise ScheduleError("setting plan is not a known mask-only edit")
        if raw not in (original, expected):
            raise ScheduleError("setting record differs from the complete before/after images")
        identity()
        if action == "recover" and raw == original and original != expected:
            return {"state": "not-applied"}
        if action == "apply" and raw != original:
            raise ScheduleError("setting was changed since prepare")
        if action == "apply":
            positions = _physical_positions(spans)
            if len(positions) != RECORD_LEN:
                raise ScheduleError("setting spans are not exactly twenty bytes")
            for i in range(RECORD_LEN):
                if original[i] != expected[i]:
                    fh.seek(positions[i])
                    if fh.write(expected[i:i+1]) != 1:
                        raise ScheduleError("short setting write")
        fh.flush()
        os.fsync(fh.fileno())
        current, current_spans, current_binding = _locate_reader(reader, hfs)
        current_binding["image"] = identity()
        if current != expected or current_binding != binding or current_spans != spans:
            raise ScheduleError("setting readback/binding did not match")
        return {"state": "already-off" if original == expected else "disabled"}


def _require_inherited_lease(fd: int | None, path: Path | None) -> None:
    """Keep the inherited SAME open-file description alive; never LOCK_UN a duplicate.

    The app validates custody before exec. Check inode/type here so a wrong descriptor
    cannot authorize the actual editor; process exit closes it after final readback.
    """
    import stat
    if fd is None or path is None:
        raise ScheduleError("transaction requires an inherited storage lease")
    held, named = os.fstat(fd), os.stat(path, follow_symlinks=False)
    if (not stat.S_ISREG(held.st_mode) or held.st_nlink != 1
            or (held.st_dev, held.st_ino) != (named.st_dev, named.st_ino)):
        raise ScheduleError("storage lease descriptor does not match")

def summary_token(edit: dict | None) -> str:
    """`su_schedule=` for a verdict line: what the lane did to the clone's schedule."""
    if edit is None:
        return "su_schedule=as-installed"
    if edit.get("absent"):
        return f"su_schedule=absent({edit['absent']})"
    if not edit.get("changed"):
        return f"su_schedule=already-off(sha={edit['after_sha256']})"
    return f"su_schedule=disabled-on-clone(sha={edit['after_sha256']})"


# ---------------------------------------------------------------------------------------------
# boot-log signature


@dataclass
class Report:
    ready: bool = False
    requested: bool = False
    dialog_cleared: bool = False
    engine_before_request: int = 0
    engine_after_request: int = 0
    scheduler_seen: int = 0
    ui_before_request: int = 0
    first_engine_ticks: int | None = None
    receipt_apps: list[str] = field(default_factory=list)

    @property
    def engine_seen(self) -> bool:
        return (self.engine_before_request + self.engine_after_request) > 0

    @property
    def panel_seen_before_request(self) -> bool:
        """The 'Software Update' panel app was sampled before the request.

        Observed with the check ending (7/7 such runs powered off on 2026-11-14), but NOT proof
        that it ended: r2-st-asis-2 sampled the Engine again one tick after the panel app. It is
        therefore used only to REFUSE the excuse below (the conservative direction), never to
        grant one.
        """
        return self.ui_before_request > 0

    @property
    def signature(self) -> bool:
        """The Engine sampled AFTER the Shut Down request (it was running when Shut Down was
        asked for), the guest confirmed and cleared the dialog, and no panel sighting before the
        request. An Engine seen only earlier does not excuse a stall: that could be an emulator
        Shut Down bug after an unrelated early Engine run (#3012 review, fixtures A1/A2)."""
        return (self.engine_after_request > 0 and not self.panel_seen_before_request
                and self.requested and self.dialog_cleared)

    def to_dict(self) -> dict:
        return {"ready": self.ready, "requested": self.requested,
                "dialog_cleared": self.dialog_cleared,
                "engine_before_request": self.engine_before_request,
                "engine_after_request": self.engine_after_request,
                "scheduler_seen": self.scheduler_seen,
                "ui_before_request": self.ui_before_request,
                "first_engine_ticks": self.first_engine_ticks,
                "receipt_apps": self.receipt_apps, "signature": self.signature}

    def token(self) -> str:
        """`guest_su=` for a verdict line. Observations only; see the module limits."""
        if not self.engine_seen and not self.scheduler_seen and not self.ui_before_request:
            return "guest_su=not-seen"
        # `panel-seen`: the panel app was sampled before the request (NOT proof the check had
        # ended); `running`: the Engine was sampled and the panel was not.
        state = ("panel-seen" if self.panel_seen_before_request else
                 "running" if self.engine_seen else "scheduler-only")
        return (f"guest_su={state}(engine={self.engine_before_request}+"
                f"{self.engine_after_request} ui={self.ui_before_request})")


def scan(log: str) -> Report:
    """Count Software Update process observations after READY, split at the Shut Down request."""
    rep = Report()
    for line in log.splitlines():
        if not rep.ready:
            rep.ready = READY_MARKER in line
            continue
        if REQUEST_MARKER in line:
            rep.requested = True
            continue
        if CLEARED_MARKER in line and rep.requested:
            rep.dialog_cleared = True
            continue
        m = APP_RE.search(line)
        if m:
            app = m["app"]
            if app == ENGINE:
                if rep.requested:
                    rep.engine_after_request += 1
                else:
                    rep.engine_before_request += 1
                if rep.first_engine_ticks is None:
                    rep.first_engine_ticks = int(m["ticks"])
            elif app == SCHEDULER:
                rep.scheduler_seen += 1
            elif app == UI_APP and not rep.requested:
                rep.ui_before_request += 1
            continue
        m = RECEIPT_APP_RE.search(line)
        if m:
            rep.receipt_apps.append(f"{m['when']}:{m['app']}")
            if m["app"] == ENGINE:
                rep.engine_after_request += 1
    return rep


# Crash signatures that end any excuse (#3012 review B2). Narrow on purpose: the generic word
# FATAL also appears in benign tables ("[REALM-SPLIT] interp-all  FATAL  0"), so only the
# emulator's own fatal forms count: a host signal report line, a bracketed "] FATAL" receipt,
# the NK fatal line. `[HOST-QUIT]` counts because the excuse is judged on the log as it stood
# AT THE TIMEOUT, before the harness asked for any teardown: one there was not ours.
CRASH_RE = re.compile(r"^(?:SIG(?:SEGV|BUS|ILL|ABRT|FPE|TRAP))\b|\] FATAL\b|EXC-NK FATAL|"
                      r"^\[HOST-QUIT\]", re.MULTILINE)
AF0_RECEIPT_RE = re.compile(r"\[POWER-RECEIPT\][^\n]* AF0=(?P<v>[0-9a-fA-F]{4})")
AF0_LIVE_RE = re.compile(r"AF0-LIVE [^\n]*to=(?P<v>[0-9a-fA-F]{4})")
# 0000 is clear and ffff is the boot-time initialisation transition (AGENTS.md); anything
# else is a DSErrCode (dsAddressErr 0002, dsLineFErr 000a, ...).
AF0_CLEAN = {"0000", "ffff"}


@dataclass(frozen=True)
class Excuse:
    granted: bool
    reason: str
    af0_readings: int = 0


def stall_excuse(log_at_timeout: str, *, timed_out: bool, exit_code: int | None,
                 dserr_status: str | None = None) -> Excuse:
    """THE one predicate every lane uses to decide UNMEASURED(guest-software-update-running).

    Granted only when ALL hold; anything else leaves the lane's own FAIL:
      1. a Shut Down TIMEOUT: the harness's bound expired with the emulator still running
         (``timed_out`` and no exit code). Any exit, clean or not, is judged by the lane;
      2. no crash signature (CRASH_RE) in the log as it stood at the timeout;
      3. DSErrCode clear for the whole run by every reading the log carries: the
         `[POWER-RECEIPT] AF0=` fields (printed at the request and every 30 s after the
         confirm on every lane) and `AF0-LIVE ... to=` transitions, plus ``dserr_status`` from
         ss-screen-verdict's reader where the lane has one ("error" refuses). With NO reading
         at all the excuse is refused, not granted blind: every recorded stall carries
         post-request receipts, so their absence means this is not the measured condition;
      4. the Software Update signature (``Report.signature``: Engine sampled after the request,
         dialog cleared, no panel sighting before the request).
    Never a PASS. What it does NOT establish: that the Engine caused the stall; only that the
    run matches the measured Software Update stall and nothing else observable went wrong.
    """
    if not timed_out or exit_code is not None:
        return Excuse(False, f"not a Shut Down timeout (exit={exit_code})")
    crash = CRASH_RE.search(log_at_timeout)
    if crash:
        return Excuse(False, f"crash signature at the timeout: {crash.group(0)!r}")
    values = [m["v"].lower() for m in AF0_RECEIPT_RE.finditer(log_at_timeout)]
    values += [m["v"].lower() for m in AF0_LIVE_RE.finditer(log_at_timeout)]
    bad = sorted({v for v in values if v not in AF0_CLEAN})
    if bad or dserr_status == "error":
        return Excuse(False, f"DSErrCode $AF0 error ({','.join(bad) or dserr_status})", len(values))
    if not values:
        return Excuse(False, "no $AF0 reading in the log; excuse refused", 0)
    if not scan(log_at_timeout).signature:
        return Excuse(False, "no Software Update signature", len(values))
    return Excuse(True, f"$AF0 clear in {len(values)} reading(s)", len(values))


def explain(rep: Report, excuse: Excuse | None = None) -> str:
    af0 = f" ({excuse.reason})" if excuse is not None else ""
    return (f"{OUTCOME}{af0}: Shut Down confirmed and cleared while Mac OS 9's scheduled Software "
            f"Update Engine was running (seen {rep.engine_before_request} time(s) before and "
            f"{rep.engine_after_request} after the request; panel app not seen); the guest did "
            f"not power off. A guest Mac OS behaviour on its scheduled day, not an emulator "
            f"verdict (#3011). Recognise it with: {GREP}")


# ---------------------------------------------------------------------------------------------
# product entry point (#3013)


def schedule_dict(sched: Schedule) -> dict:
    """What the app shows and records about a schedule; `on` is the mask being non-zero."""
    return {"on": bool(sched.mask), "mask": sched.mask, "flags": sched.flags,
            "days": sched.days, "from": f"{sched.stamp:%H:%M}", "record": sched.raw.hex(),
            "describe": sched.describe()}


def main(argv: list[str] | None = None) -> int:
    """`read|disable --image PATH`: one JSON line on stdout, for SheepStation (#3013).

    Exit 0 with {"ok": true, ...} for a schedule read, an edit (or an already-off record), or an
    absent schedule ({"absent": token}); exit 2 with {"ok": false, "error": ...} for anything the
    reader or the edit refused. The caller owns WHEN this may run (stopped Mac, storage lease
    held, a disk inside the Mac's own bundle); this script only refuses unsafe bytes.
    """
    import argparse  # noqa: PLC0415

    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("action", choices=("read", "disable", "prepare", "apply", "recover"))
    parser.add_argument("--image", required=True, type=Path)
    parser.add_argument("--lease-fd", type=int)
    parser.add_argument("--lease-path", type=Path)
    args = parser.parse_args(argv)
    try:
        if args.action in ("prepare", "apply", "recover"):
            _require_inherited_lease(args.lease_fd, args.lease_path)
            data = sys.stdin.read(16385) if args.action != "prepare" else ""
            if len(data) > 16384:
                raise ScheduleError("setting plan is too large")
            out = {"ok": True, **transaction(args.image, args.action, json.loads(data) if data else None)}
        elif args.action == "read":
            out = {"ok": True, "schedule": schedule_dict(read_schedule(args.image))}
        else:
            out = {"ok": True, "receipt": disable_schedule(args.image)}
    except ScheduleAbsent as exc:
        out = {"ok": True, "absent": exc.token, "reason": str(exc)}
    except (ScheduleError, OSError, ValueError, TypeError, struct.error) as exc:
        print(json.dumps({"ok": False, "error": str(exc)}))
        return 2
    print(json.dumps(out, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
