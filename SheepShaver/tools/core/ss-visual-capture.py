#!/usr/bin/env python3
"""Boot through the slot protocol with VNC on, and capture a timed frame series.

WHY THIS EXISTS (#1151 VISUAL-EVIDENCE lane): every "how far did the boot get"
judgement in the #1151 campaign came from log signals alone ([SYSV], [READY],
[ATA] read=N, PROGRESS hwm). A guest sitting on a modal dialog waiting for a
click it will never get is INDISTINGUISHABLE from a NanoKernel park under
log-only instrumentation -- both simply fail to emit [READY]. This tool answers
"what is actually on screen" and, by hashing consecutive frames, "is the picture
still changing".

It does NOT click, type, or move the pointer. Observation only: the vncdotool
client is used exclusively for captureScreen. An interacted run is not a clean
observation, so no input primitive is imported here.

WATCHING A RUN (#1701): this tool is not "the headless one". The arm it boots already
serves VNC -- it prints `vncport=N`, and `open vnc://localhost:N` shows the exact run,
with zero prefs delta. `--gui` additionally asks for a native window (relayed as
ss-slot-boot.sh --gui-with-vnc, which keeps the VNC keys this tool requires; the plain
`--gui` of the launchers strips them and is a different arm). Window+VNC coexistence has
never been measured -- if no window appears, the capture is unaffected.

RUN PROVENANCE, NOT RECENCY OR LABEL (#1936): /tmp/ss-slots/ is global across
agents, and a label is not unique -- recipes reuse one, and finished run dirs stay
for an hour. This script pins its own run from the slot LEASE whose wrapper_pid is
a descendant of the `sheep boot` process it launched and whose emu_pid names a
live descendant of that wrapper, then checks that identity around every frame. It never picks the newest directory, and it never picks a
directory because of its label. Anything that breaks that proof (two leases in our
tree, a rollover while our wrapper still runs, our own lease contradicting the
launch) is FATAL-HARNESS, exit 4, nothing scored and no run record retained.

THE EVIDENCE DIRECTORY IS SELF-CONTAINED BY CONSTRUCTION (#1349): the frames are
never the whole measurement. Every census line, witness count and `[NW-VM-SHADOW]`
receipt lands in the emulator's `boot.log`, which lives in the SLOT RUN DIRECTORY --
which `README-slots.md` prunes after 60 minutes. An agent that shipped `--out` as its
evidence directory shipped PNGs and a manifest and left the measurement behind:
"I nearly wrote up a run whose evidence dir held only PNGs and a manifest."
So this tool COPIES the run's text records (`boot.log`, `jit_diag.log`, `launch`,
`prefs`, `verdict`, `host-conditions`, and any `crash-report-*.ips` the wrapper
retained) into `--out`
when the run ends, and records in the manifest which
ones it got. `--no-retain-logs` opts out; a copy failure is recorded, never fatal, and
never changes the SCREEN-VERDICT exit code.

WHOLE-FILE HASHING IS NOT A DETERMINISM SIGNAL ONCE THE FINDER IS UP (#1298):
the menu-bar clock advances once a minute, so two frames of one settled desktop
differ in the PNG sha256 for a reason that has nothing to do with the boot.
Measured on this rig: `armA-finder.png` vs `armA-late.png`, one boot four
minutes apart, differ in exactly one 8x9 pixel box, `(514, 5, 522, 14)` -- the
clock glyphs. `--exclude-rect` masks named rects before hashing so
"is the picture still changing" stops answering "has a minute elapsed".
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import time
import zlib
from pathlib import Path
from typing import NamedTuple

SLOTS_ROOT = Path("/tmp/ss-slots")
DEFAULT_SCHEDULE = "8,15,25,40,60,90,120,150,180,205"
# The slot wrapper may spend its whole exclusive wait (NS_HOST_EXCLUSIVE_WAIT_SECONDS,
# default NS_HOST_WAIT = 7200 s since Ken's one-bound decision of 2026-11-08) before
# publishing a lease. Give it a small setup margin so a valid queued run is still
# attributable.
DEFAULT_PIN_TIMEOUT_S = 7260
MAX_PIN_TIMEOUT_S = 7260
VNC_READY_TIMEOUT_S = 30


def pin_timeout_seconds(value: str) -> float:
    try:
        seconds = float(value)
    except ValueError as exc:
        raise argparse.ArgumentTypeError("pin timeout must be a number of seconds") from exc
    if not math.isfinite(seconds) or not 0 < seconds <= MAX_PIN_TIMEOUT_S:
        raise argparse.ArgumentTypeError(
            f"pin timeout must be finite and in (0, {MAX_PIN_TIMEOUT_S}] seconds")
    return seconds

PNG_MAGIC = b"\x89PNG\r\n\x1a\n"
# Channel count per PNG colour type, 8-bit only. Palette (3) and 16-bit are
# deliberately absent: a masked hash over a mis-decoded buffer is worse than no
# masked hash at all, so an unexpected encoding must raise, never degrade.
PNG_CHANNELS = {0: 1, 2: 3, 4: 2, 6: 4}
# Versioned prefix over the masked buffer. It pins the hash to this masking
# scheme AND to the frame geometry, so a hash can never be compared across a
# resolution change or a later change of masking convention.
REGION_HASH_DOMAIN = b"ns-visual-region-v1\n"


class PngDecodeError(RuntimeError):
    """The PNG is not an encoding this masker can hash honestly."""


def decode_png(blob: bytes) -> tuple[int, int, int, bytearray]:
    """Return (width, height, channels, pixels) for an 8-bit non-interlaced PNG.

    Stdlib only (zlib + struct). This tool's runtime already needs no imaging
    library and adding one for a rectangle fill would make the capture path
    depend on it; the supported-encoding set is kept narrow and loud instead.
    """
    if not blob.startswith(PNG_MAGIC):
        raise PngDecodeError("not a PNG (bad signature)")
    pos = len(PNG_MAGIC)
    header = None
    idat = bytearray()
    while pos + 8 <= len(blob):
        (length,) = struct.unpack(">I", blob[pos:pos + 4])
        kind = blob[pos + 4:pos + 8]
        body = blob[pos + 8:pos + 8 + length]
        pos += 12 + length                      # 4 len + 4 type + data + 4 crc
        if kind == b"IHDR":
            header = struct.unpack(">IIBBBBB", body)
        elif kind == b"IDAT":
            idat += body
        elif kind == b"IEND":
            break
    if header is None:
        raise PngDecodeError("PNG has no IHDR")
    width, height, depth, colour, compression, filtering, interlace = header
    if depth != 8:
        raise PngDecodeError(f"unsupported PNG bit depth {depth} (need 8)")
    if colour not in PNG_CHANNELS:
        raise PngDecodeError(f"unsupported PNG colour type {colour}")
    if compression != 0 or filtering != 0:
        raise PngDecodeError("unsupported PNG compression/filter method")
    if interlace != 0:
        raise PngDecodeError("interlaced PNG is not supported")
    channels = PNG_CHANNELS[colour]
    raw = zlib.decompress(bytes(idat))
    stride = width * channels
    if len(raw) != (stride + 1) * height:
        raise PngDecodeError(
            f"PNG payload is {len(raw)} bytes, expected {(stride + 1) * height}")

    out = bytearray(stride * height)
    prev = bytearray(stride)
    src = 0
    for y in range(height):
        ftype = raw[src]
        src += 1
        line = bytearray(raw[src:src + stride])
        src += stride
        if ftype == 1:                          # Sub
            for i in range(channels, stride):
                line[i] = (line[i] + line[i - channels]) & 0xFF
        elif ftype == 2:                        # Up
            for i in range(stride):
                line[i] = (line[i] + prev[i]) & 0xFF
        elif ftype == 3:                        # Average
            for i in range(stride):
                left = line[i - channels] if i >= channels else 0
                line[i] = (line[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif ftype == 4:                        # Paeth
            for i in range(stride):
                left = line[i - channels] if i >= channels else 0
                up = prev[i]
                upleft = prev[i - channels] if i >= channels else 0
                p = left + up - upleft
                pa, pb, pc = abs(p - left), abs(p - up), abs(p - upleft)
                if pa <= pb and pa <= pc:
                    pred = left
                elif pb <= pc:
                    pred = up
                else:
                    pred = upleft
                line[i] = (line[i] + pred) & 0xFF
        elif ftype != 0:
            raise PngDecodeError(f"unknown PNG row filter {ftype} on row {y}")
        out[y * stride:(y + 1) * stride] = line
        prev = line
    return width, height, channels, out


def parse_rect(text: str) -> tuple[int, int, int, int]:
    """Parse an `X,Y,W,H` exclude-rect. Rejects anything it cannot mask exactly."""
    parts = text.split(",")
    if len(parts) != 4:
        raise argparse.ArgumentTypeError(f"exclude-rect must be X,Y,W,H (got {text!r})")
    try:
        x, y, w, h = (int(p.strip()) for p in parts)
    except ValueError:
        raise argparse.ArgumentTypeError(f"exclude-rect must be four integers (got {text!r})")
    if x < 0 or y < 0 or w <= 0 or h <= 0:
        raise argparse.ArgumentTypeError(
            f"exclude-rect needs x,y >= 0 and w,h > 0 (got {text!r})")
    return (x, y, w, h)


def region_digest(blob: bytes, rects: list[tuple[int, int, int, int]]) -> dict[str, object]:
    """Hash the frame with `rects` blanked, and report how much was actually hashed.

    ANTI-GAMING: the fraction is recorded next to the hash because a mask can be
    shopped for until nothing that varies is left inside it, at which point the
    "unchanged" verdict is trivially true. A reader who cannot see how much of
    the frame the hash covers cannot tell that apart from a real convergence.
    """
    width, height, channels, pixels = decode_png(blob)
    total = width * height
    masked = bytearray(total)                   # 1 == excluded from the hash
    for (x, y, w, h) in rects:
        x1, y1 = min(x + w, width), min(y + h, height)
        for row in range(min(y, height), y1):
            base = row * width
            for col in range(min(x, width), x1):
                masked[base + col] = 1
    excluded = sum(masked)
    for index in range(total):
        if masked[index]:
            off = index * channels
            for c in range(channels):
                pixels[off + c] = 0
    digest = hashlib.sha256()
    digest.update(REGION_HASH_DOMAIN)
    digest.update(struct.pack(">III", width, height, channels))
    digest.update(pixels)
    return {
        "region_sha256": digest.hexdigest(),
        # The exact rect list this hash was taken under. A hash whose region is
        # not recorded beside it cannot be interpreted by a later reader.
        "region_exclude_rects": [list(r) for r in rects],
        "region_frame_pixels": total,
        "region_excluded_pixels": excluded,
        "region_hashed_pixel_fraction": round((total - excluded) / total, 6) if total else 0.0,
    }


# The run-directory text records copied into --out when a run ends. `boot.log`
# is FIRST because it is the measurement: every census/witness/[NW-VM-SHADOW]
# line the write-up will quote is in it, and it is the one that disappears when
# the slot prunes. The rest are what makes the copy interpretable later:
# `launch` carries rom_md5/boot_sig (README-slots: identify an arm from launch,
# never from its label), `prefs` is the arm's configuration, `verdict` the
# wrapper's own adjudication. Only text records -- per-run *.dsk/ata-clone-*
# images are deliberately NOT copied (multi-GB, and provenance for them is in
# `launch`). `host-conditions` is the wrapper's before/after snapshot of load,
# power source, thermal warnings and Low Power Mode (#1608): the same arm stalled
# or advanced with host throttling, so an outcome without it is not comparable.
RETAINED_RUN_FILES = ("boot.log", "jit_diag.log", "launch", "prefs", "verdict",
                      "host-conditions")
CRASH_REPORT_GLOB = "crash-report-*.ips"


def retain_run_files(rundir: Path, out: Path) -> list[dict[str, object]]:
    """Copy the run's text records into the evidence dir; report what was got.

    Returns one record per name in RETAINED_RUN_FILES with status
    `copied` / `absent` / `error` / `same-path`, so a reader of manifest.json can
    tell "the emulator wrote no jit_diag.log" from "the copy failed" from "nobody
    tried". An ABSENT file is not an error: jit_diag.log is created lazily by the
    JIT and `verdict` only exists when the wrapper adjudicated something.
    """
    records: list[dict[str, object]] = []
    for name in RETAINED_RUN_FILES:
        src = rundir / name
        dst = out / name
        record: dict[str, object] = {"name": name, "source": str(src)}
        try:
            if not src.is_file():
                record["status"] = "absent"
            elif src.resolve() == dst.resolve():
                # --out pointed inside the rundir; the file is already here and
                # copying it onto itself would truncate the evidence.
                record["status"] = "same-path"
                record["bytes"] = src.stat().st_size
            else:
                shutil.copy2(src, dst)
                record["status"] = "copied"
                record["bytes"] = dst.stat().st_size
        except Exception as exc:                          # never fail a finished run
            record["status"] = "error"
            record["error"] = f"{type(exc).__name__}: {exc}"
        records.append(record)
    # macOS crash reports ss-slot-boot.sh matched to this run's emu_pid (#1608).
    # Their names carry the pid, so they are globbed rather than listed; zero
    # matches is recorded as `absent` (a clean exit writes none, and "none" is
    # not proof of no crash -- see README-slots.md).
    crash_records: list[dict[str, object]] = []
    try:
        crash_reports = sorted(rundir.glob(CRASH_REPORT_GLOB))
    except Exception as exc:                              # never fail a finished run
        crash_reports = []
        crash_records.append({"name": CRASH_REPORT_GLOB, "status": "error",
                              "error": f"{type(exc).__name__}: {exc}"})
    for src in crash_reports:
        dst = out / src.name
        record = {"name": src.name, "source": str(src)}
        try:
            if src.resolve() == dst.resolve():
                record["status"] = "same-path"
                record["bytes"] = src.stat().st_size
            else:
                shutil.copy2(src, dst)
                record["status"] = "copied"
                record["bytes"] = dst.stat().st_size
        except Exception as exc:                          # never fail a finished run
            record["status"] = "error"
            record["error"] = f"{type(exc).__name__}: {exc}"
        crash_records.append(record)
    if not crash_records:
        crash_records.append({"name": CRASH_REPORT_GLOB,
                              "source": str(rundir / CRASH_REPORT_GLOB),
                              "status": "absent"})
    records.extend(crash_records)
    return records


class RunIdentityError(RuntimeError):
    """This capture cannot prove which run it is observing. Nothing is scored."""


# A NamedTuple, not a dataclass: the tests (and test_ss_screen_verdict) load this file
# with importlib without registering it in sys.modules, which @dataclass requires.
class RunIdentity(NamedTuple):
    """The one run this capture launched, pinned from its slot lease at start (#1936).

    The label is NOT the identity. A label is a human handle that recipes reuse
    (`--label vmon-finder`), and the slot keeps finished run dirs for an hour, so a
    label names a SET of runs. The identity is the slot lease whose `wrapper_pid` is a
    descendant of the process this tool itself launched, plus the run dir that lease
    names, pinned by inode, and its live emulator descendant. It is the #1877
    `LifecycleLeaseIdentity` model, cut down to what a VNC observer needs: no emulator binary check, because `sheep boot`
    resolves the binary and this tool never learns it.
    """
    lease_path: Path
    rundir: Path
    rundir_text: str
    wrapper_pid: int
    emu_pid: int
    start: int
    label: str
    rundir_dev: int
    rundir_ino: int

    def snapshot(self) -> tuple[str, int, int, int, str]:
        return (self.rundir_text, self.wrapper_pid, self.emu_pid, self.start, self.label)


def slots_root() -> Path:
    """The wrapper honours NS_SLOTS_ROOT, so the observer must look where it writes."""
    return Path(os.environ.get("NS_SLOTS_ROOT") or SLOTS_ROOT)


def host_processes() -> dict[int, dict[str, int]]:
    """pid -> {ppid}. Zombies are left out: an exited process owns no live run."""
    proc = subprocess.run(["ps", "-axo", "pid=,ppid=,stat="],
                          capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        raise RunIdentityError("host process census (ps) failed")
    table: dict[int, dict[str, int]] = {}
    for line in proc.stdout.splitlines():
        fields = line.split()
        if len(fields) >= 3 and fields[0].isdigit() and fields[1].isdigit():
            if not fields[2].startswith("Z"):
                table[int(fields[0])] = {"ppid": int(fields[1])}
    return table


def is_descendant(pid: int, ancestor: int, processes: dict[int, dict[str, int]]) -> bool:
    seen: set[int] = set()
    while pid and pid not in seen:
        if pid == ancestor:
            return True
        seen.add(pid)
        entry = processes.get(pid)
        if entry is None:
            return False
        pid = int(entry.get("ppid", 0))
    return False


def read_key_values(path: Path) -> dict[str, str] | None:
    """A lease or launch record as key=value, first occurrence wins. None if absent,
    a symlink, or unreadable: a record we cannot open unambiguously proves nothing."""
    try:
        if path.is_symlink() or not path.is_file():
            return None
        text = path.read_text(errors="replace")
    except OSError:
        return None
    values: dict[str, str] = {}
    for line in text.splitlines():
        key, sep, value = line.partition("=")
        if sep and key not in values:
            values[key] = value
    return values


def _judge_lease(lease_path: Path, label: str, invocation_pid: int, invocation_start: int,
                 processes: dict[int, dict[str, int]], *, refresh_processes=None) -> tuple[str, object]:
    """Classify one slot lease: ("foreign", None), ("wait", reason), ("refuse", reason)
    or ("ours", RunIdentity).

    ORDER MATTERS. Ownership is decided FIRST and only by the process tree, so a
    lease that merely shares our label is "foreign" and never read further. Only
    after a lease is proved to name our own wrapper are its other fields checked,
    and then a wrong value is a refusal, not a skip: our wrapper declaring the wrong
    label or run dir means identity is lost, and guessing past that is the #1936 bug.
    A MISSING value is "wait": ss-slot-boot.sh writes the lease, then the launch
    record, then appends emu_pid, so a reader can see each half-written.
    """
    lease = read_key_values(lease_path)
    if lease is None:
        return "foreign", None
    wrapper_text = lease.get("wrapper_pid", "")
    if not wrapper_text.isdigit() or int(wrapper_text) <= 1:
        return "foreign", None
    wrapper_pid = int(wrapper_text)
    if wrapper_pid not in processes or not is_descendant(wrapper_pid, invocation_pid, processes):
        return "foreign", None
    if lease.get("dry_run") == "1":
        return "refuse", f"{lease_path}: our wrapper holds a dry-run lease"
    for key in ("label", "start", "rundir"):
        if not lease.get(key):
            return "wait", f"{lease_path}: our lease has no {key}= yet"
    if lease["label"] != label:
        return "refuse", (f"{lease_path}: our wrapper's lease declares label="
                          f"{lease['label']!r}, not {label!r}")
    if not lease["start"].isdigit():
        return "refuse", f"{lease_path}: our lease start={lease['start']!r} is not a time"
    start = int(lease["start"])
    if start < invocation_start:
        return "refuse", f"{lease_path}: our lease start={start} predates this launch"
    rundir_text = lease["rundir"]
    rundir = Path(rundir_text)
    if rundir.is_symlink():
        return "refuse", f"{lease_path}: our run dir {rundir} is a symlink"
    if not rundir.is_dir():
        return "wait", f"{lease_path}: our run dir {rundir} does not exist yet"
    slot_dir = lease_path.parent
    try:
        in_slot = (rundir.is_absolute() and rundir.parent.name == "runs" and
                   rundir.parent.samefile(slot_dir / "runs"))
    except OSError:
        in_slot = False
    if not in_slot:
        return "refuse", f"{lease_path}: run dir {rundir} is not this slot's runs/<run>"
    # ss-slot-boot.sh names the run dir `<stamp>.$$` -- its own pid. A dir whose
    # suffix is not our wrapper's pid was created by some other wrapper.
    if not rundir.name.endswith(f".{wrapper_pid}"):
        return "refuse", f"{lease_path}: run dir {rundir.name} is not named for wrapper {wrapper_pid}"
    launch = read_key_values(rundir / "launch")
    if launch is None or "label" not in launch:
        return "wait", f"{rundir}/launch has no label= yet"
    if launch["label"] != label:
        return "refuse", (f"{rundir}/launch declares label={launch['label']!r}, "
                          f"but our lease declares {label!r}")
    # The wrapper publishes its lease before launching the emulator. Wait for that
    # append, then require a live child: a live wrapper alone can still be waiting
    # or cleaning up a failed launch, and must not authenticate guest evidence.
    if "emu_pid" not in lease:
        return "wait", f"{lease_path}: our lease has no emu_pid= yet"
    emu_text = lease["emu_pid"]
    if not emu_text.isascii() or not emu_text.isdigit() or int(emu_text) <= 1:
        return "refuse", f"{lease_path}: our lease emu_pid={emu_text!r} is not a valid PID"
    emu_pid = int(emu_text)
    # The discovery census can predate the wrapper's emu_pid append. Sample again
    # after reading the published PID, so a newly launched child is not rejected
    # merely because it did not exist in that older table. Recheck wrapper ancestry
    # in the same fresh sample; this remains a point-in-time ownership witness.
    if refresh_processes is not None:
        processes = refresh_processes()
        refreshed_lease = read_key_values(lease_path)
        keys = ("wrapper_pid", "emu_pid", "start", "label", "rundir", "dry_run")
        if (refreshed_lease is None or
                any(refreshed_lease.get(key) != lease.get(key) for key in keys)):
            return "refuse", f"{lease_path}: lease changed during emulator authentication"
        if (wrapper_pid not in processes or
                not is_descendant(wrapper_pid, invocation_pid, processes)):
            return "refuse", f"{lease_path}: owned wrapper is no longer live in our launch tree"
    if emu_pid not in processes:
        return "refuse", f"{lease_path}: published emulator {emu_pid} is not live"
    if emu_pid == wrapper_pid or not is_descendant(emu_pid, wrapper_pid, processes):
        return "refuse", f"{lease_path}: emulator {emu_pid} is not descended from our wrapper"
    stat = rundir.stat()
    return "ours", RunIdentity(lease_path=lease_path, rundir=rundir, rundir_text=rundir_text,
                               wrapper_pid=wrapper_pid, emu_pid=emu_pid, start=start, label=label,
                               rundir_dev=stat.st_dev, rundir_ino=stat.st_ino)


def pin_own_run(label: str, invocation_pid: int, invocation_start: int, deadline: float, *,
                proc: subprocess.Popen | None = None, root: Path | None = None,
                processes=host_processes, poll: float = 0.25) -> RunIdentity:
    """Pin the run THIS invocation launched, or refuse. Never picks by label or recency.

    Old same-label run dirs are never candidates: only CURRENT slot leases are read,
    and only one whose wrapper descends from `invocation_pid` can be ours. That makes
    "adopt another agent's older run" (#1882 phase 2d V) impossible by construction,
    and a reused --label (#1760 Q1b) irrelevant. What still refuses: two leases owned
    by our tree (ambiguous), any field of our own lease or launch record that
    contradicts this launch, and no lease of ours before the relay exits or the
    deadline passes. The emulator must be live in our wrapper tree at this initial
    pin; that establishes ownership and launch, not guest health.
    """
    root = root or slots_root()
    last = "no slot lease named a wrapper descended from this launch"
    while time.monotonic() < deadline:
        table = processes()
        owned: list[tuple[str, object]] = []
        for lease_path in sorted(root.glob("slot*/lease")):
            verdict, detail = _judge_lease(lease_path, label, invocation_pid,
                                           invocation_start, table, refresh_processes=processes)
            if verdict != "foreign":
                owned.append((verdict, detail))
        if len(owned) > 1:
            raise RunIdentityError(f"ambiguous: {len(owned)} slot leases name wrappers "
                                   f"descended from this launch: {owned}")
        if owned:
            verdict, detail = owned[0]
            if verdict == "ours":
                return detail  # type: ignore[return-value]
            if verdict == "refuse":
                raise RunIdentityError(str(detail))
            last = str(detail)
        if proc is not None and proc.poll() is not None:
            raise RunIdentityError(f"launcher exited before its run could be pinned ({last})")
        time.sleep(poll)
    raise RunIdentityError(f"no slot lease pinned before the deadline: {last}")


def discard_frame(record: dict[str, object], png: Path, reason: str) -> None:
    """Drop a frame that cannot be attributed to this run, and say so in the record."""
    for key in ("sha256", "region_sha256", "changed_basis", "bytes",
                "region_hashed_pixel_fraction", "changed_since_previous"):
        record.pop(key, None)
    record["discarded"] = reason
    try:
        png.unlink()
    except OSError:
        pass
    print(f"[visual] {png.name} DISCARDED: {reason}", flush=True)


def rundir_intact(identity: RunIdentity) -> bool:
    """The pinned run dir is still the same directory (inode) and still ours by label."""
    try:
        if identity.rundir.is_symlink():
            return False
        stat = identity.rundir.stat()
    except OSError:
        return False
    if (stat.st_dev, stat.st_ino) != (identity.rundir_dev, identity.rundir_ino):
        return False
    launch = read_key_values(identity.rundir / "launch")
    return launch is not None and launch.get("label") == identity.label


def run_state(identity: RunIdentity, invocation_pid: int, processes=host_processes) -> str:
    """Re-check the pinned lease around a capture: "live", "released" or "succeeded".

    "live": the slot lease still names our run and is not released, so no other run
    can hold this slot's VNC port. "released": the same lease carries exit_status=
    or the authenticated emulator has exited before wrapper cleanup; the slot
    still names our run, so no successor has the slot yet. "succeeded":
    our wrapper is gone and the lease names another run, so a frame taken after our
    last "live" check may show the successor's guest. RAISES when the lease names
    another run while OUR wrapper is still alive in our tree: that is a rollover
    under a live run, and identity is lost.
    """
    lease = read_key_values(identity.lease_path)
    table = processes()
    if lease is not None:
        current = (lease.get("rundir", ""), int(lease["wrapper_pid"])
                   if lease.get("wrapper_pid", "").isdigit() else -1,
                   int(lease["emu_pid"]) if (lease.get("emu_pid", "").isascii() and
                                              lease.get("emu_pid", "").isdigit()) else -1,
                   int(lease["start"]) if lease.get("start", "").isdigit() else -1,
                   lease.get("label", ""))
        if current == identity.snapshot():
            if not rundir_intact(identity):
                raise RunIdentityError(f"pinned run dir {identity.rundir} was replaced or relabelled")
            # An authenticated emulator can exit before wrapper cleanup appends
            # exit_status. Stop taking frames, but retain its own run's artifacts:
            # normal guest exit is not a retroactive identity refusal.
            if "exit_status" in lease or identity.emu_pid not in table:
                return "released"
            if (identity.emu_pid == identity.wrapper_pid or
                    not is_descendant(identity.emu_pid, identity.wrapper_pid, table)):
                raise RunIdentityError(f"pinned emulator {identity.emu_pid} left our wrapper tree")
            return "live"
    if identity.wrapper_pid in table and is_descendant(identity.wrapper_pid, invocation_pid, table):
        raise RunIdentityError(f"slot lease {identity.lease_path} rolled over to another run "
                               f"while this launch's wrapper {identity.wrapper_pid} still runs")
    return "succeeded"


def pref_value(prefs: Path, key: str) -> str | None:
    for line in prefs.read_text().splitlines():
        parts = line.split(None, 1)
        if len(parts) == 2 and parts[0] == key:
            return parts[1].strip()
    return None


def hash_frame(blob: bytes, rects: list[tuple[int, int, int, int]]) -> dict[str, object]:
    """Frame hash fields for one capture record.

    `sha256` (whole PNG file) is always present and is byte-for-byte what this
    tool has always emitted, because other lanes consume it. Region fields are
    ADDED when rects are armed; nothing existing changes shape.
    """
    fields: dict[str, object] = {"sha256": hashlib.sha256(blob).hexdigest()}
    if rects:
        fields.update(region_digest(blob, list(rects)))
        fields["changed_basis"] = "region_sha256"
    return fields


def resolved_profile_keys(repo: Path, profile: str) -> dict[str, str]:
    """Read the resolved profile view from ss-slot-boot.sh --print-resolved.

    Asking the wrapper rather than parsing the .profile here keeps ONE parser of that
    format (its own README makes that the rule) and means an inherited key resolves
    the same way every other inherited key does. An unavailable wrapper yields {} and
    every caller below then behaves as if the profile declared nothing -- which is
    honest: no expectation was ever stated, so nothing can have failed.
    """
    try:
        out = subprocess.run(
            [str(repo / "SheepShaver/tools/ss-slot-boot.sh"),
             "--print-resolved", "--profile", profile],
            capture_output=True, text=True, timeout=60)
    except (OSError, subprocess.SubprocessError):
        return {}
    if out.returncode != 0:
        return {}
    keys = {}
    for line in out.stdout.splitlines():
        if "=" in line:
            key, value = line.split("=", 1)
            keys[key] = value.strip()
    return keys


def resolved_screen_expect(repo: Path, profile: str) -> str | None:
    return resolved_profile_keys(repo, profile).get("screen_expect") or None


def parse_live_rects(value: str) -> list[tuple[int, int, int, int]]:
    """SCREEN_LIVE_RECT='X,Y,W,H;;X,Y,W,H' -> rects. ';;' matches EXPECT='a;;b'.

    A malformed value RAISES rather than being skipped: the whole point of putting the
    rect in the profile is that the arm's expectation is reviewed, and a typo that
    silently degraded the run to an unmasked CHANGING would look exactly like the bug
    #1370 is about.
    """
    return [parse_rect(part) for part in value.split(";;") if part.strip()]


def interpreter_handoff_argv(argv: list[str]) -> list[str]:
    """Remove selector occurrences from an already validated argparse argv.

    Removing them, rather than comparing executable inodes, prevents recursion
    without conflating virtualenv symlinks that share the same Python binary.
    Validated unique long-option abbreviations retain argparse's existing behavior.
    Values attached to other options (e.g. --boot-arg=--venv-python) stay literal.
    """
    forwarded = []
    index = 0
    while index < len(argv):
        token = argv[index]
        option, separator, _ = token.partition("=")
        if len(option) > 2 and option.startswith("--") and "--venv-python".startswith(option):
            index += 1 if separator else 2
        else:
            forwarded.append(token)
            index += 1
    return forwarded


ENV_NAME = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")
# A second KEY= after whitespace inside ONE --env value. `sheep boot` relays each
# --env as a single --setenv token, so "A=1 B=2" would silently become A="1 B=2".
EMBEDDED_PAIR = re.compile(r"\s[A-Za-z_][A-Za-z0-9_]*=")


def parse_env_file(path: Path) -> list[str]:
    """Read `--env-file`: one KEY=VALUE per line, `#` comments and blank lines ignored.

    WHY (#1608): in zsh an unquoted `$E` holding "--env A=1 --env B=2" is NOT
    word-split, so argparse receives one token and fails with a bare "unrecognized
    arguments". A file sidesteps shell quoting entirely. The value is everything after
    the first `=`, verbatim (no quote removal, no splitting), so a path containing a
    space survives; only the line's surrounding whitespace is stripped. A malformed line
    RAISES with its line number rather than being skipped: a dropped gate reads, in the
    boot log, exactly like a gate that was never requested.
    """
    pairs: list[str] = []
    for number, raw in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        key, sep, _ = line.partition("=")
        if not sep or not ENV_NAME.fullmatch(key):
            raise ValueError(f"{path}:{number}: expected KEY=VALUE, got {raw!r}")
        pairs.append(line)
    return pairs


def env_split_hint(argv: list[str]) -> str | None:
    """Explain the zsh unsplit-`$E` failure when argparse reports unrecognized arguments."""
    for token in argv:
        if " --env " in f" {token} " and token.strip() != "--env":
            return (f"hint: the single argument {token!r} contains ' --env ', so your shell "
                    "passed several --env pairs as ONE word (zsh does not word-split an "
                    "unquoted $VAR). Put one KEY=VALUE per line in a file and use "
                    "--env-file FILE, or pass each --env as its own argument.")
    return None


class CaptureArgumentParser(argparse.ArgumentParser):
    def error(self, message: str):  # type: ignore[override]
        hint = env_split_hint(sys.argv[1:]) if "unrecognized arguments" in message else None
        if hint:
            message = f"{message}\n{hint}"
        super().error(message)


def boot_command(repo: Path, profile: str, timeout: int, env: list[str], prefs: Path,
                 label: str, boot_args: list[str], gui: bool = False) -> list[str]:
    """The `sheep boot` argv. One `--env` per pair: sheep relays each as ONE --setenv."""
    cmd = [sys.executable, str(repo / "SheepShaver/tools/sheep"), "boot",
           "--profile", profile, "--timeout", str(timeout)]
    if gui:
        # BEFORE the `--`, as a declared sheep flag: everything after `--` is sheep's
        # passthrough positional list, and a watched run must not depend on how argparse
        # treats an option-looking token there. sheep relays it as ss-slot-boot.sh
        # --gui-with-vnc, which keeps the vncserver/vncport this tool's client requires.
        cmd += ["--gui-with-vnc"]
    for kv in env:
        cmd += ["--env", kv]
    # #3741: a capture is a diagnostic boot; --test-boot keeps the host pasteboard out of it.
    cmd += ["--", "--test-boot", "--prefs", str(prefs), "--label", label]
    cmd += boot_args
    return cmd


def main() -> int:
    ap = CaptureArgumentParser()
    ap.add_argument("--label", required=True, help="run label for the slot lease and window title. It need NOT be unique: "
                         "the run is identified by the lease its own launch creates (#1936)")
    ap.add_argument("--profile", required=True)
    ap.add_argument("--prefs", required=True, help="prefs template (must set vncserver true)")
    ap.add_argument("--timeout", type=int, default=210)
    ap.add_argument("--pin-timeout", type=pin_timeout_seconds,
                    default=DEFAULT_PIN_TIMEOUT_S, metavar="SECONDS",
                    help="maximum wait to authenticate this launch's slot lease, including "
                         "host admission (default 7260; independent of guest --timeout)")
    ap.add_argument("--env", action="append", default=[],
                    help="emulator env K=V, ONE pair per flag (repeatable). A value that "
                         "embeds a second KEY= is refused; use --env-file for many pairs")
    ap.add_argument("--env-file", type=Path, default=None, metavar="FILE",
                    help="read emulator env from FILE, one KEY=VALUE per line (# comments "
                         "allowed; values verbatim). Applied before --env, so a CLI --env "
                         "for the same key wins")
    ap.add_argument("--boot-arg", action="append", default=[],
                    help="extra ss-slot-boot.sh passthrough arg (repeatable)")
    ap.add_argument("--gui", action="store_true",
                    help="also ask for an on-screen SDL window, so a human can WATCH this "
                         "capture run (#1701). Relays ss-slot-boot.sh --gui-with-vnc, which "
                         "keeps vncserver/vncport -- this tool's client needs them -- instead "
                         "of the plain --gui that strips them. Nothing else about the arm "
                         "changes. WARNING: window+VNC coexistence has NOT been measured; if "
                         "no window appears, the capture itself is unaffected.")
    ap.add_argument("--out", required=True, help="directory to write PNGs + manifest into")
    ap.add_argument("--schedule", default=DEFAULT_SCHEDULE,
                    help="comma-separated capture times in seconds after the pinned run's "
                         "VNC port is ready")
    ap.add_argument("--exclude-rect", action="append", default=[], type=parse_rect,
                    metavar="X,Y,W,H",
                    help="blank this rect before hashing the frame (repeatable). "
                         "The clock is 500,0,140,20 at 640x480; the cursor sprite, the "
                         "Finder 'N items' string and window/icon positions drift too. "
                         "Whole-frame sha256 is still recorded unchanged.")
    ap.add_argument("--settle", type=int, default=3, metavar="N",
                    help="trailing frames that must be byte-identical before the screen "
                         "verdict will call the picture settled (default 3)")
    ap.add_argument("--screen-expect", default=None,
                    choices=("FINDER", "PARK", "PARK_LIVE", "BOMB", "CHANGING"),
                    help="override the profile's SCREEN_EXPECT= for this run. Prefer the "
                         "profile: an expectation typed on the command line is not reviewed "
                         "and is not part of the committed record of what this arm does.")
    ap.add_argument("--no-retain-logs", action="store_true",
                    help="do NOT copy the run's boot.log/jit_diag.log/launch/prefs/verdict/crash-report-*.ips "
                         "into --out. The default is to copy them, because the slot run "
                         "directory they live in is pruned and boot.log IS the measurement "
                         "(#1349). Use this only when the log is too large to duplicate.")
    ap.add_argument("--venv-python", default=None,
                    help="re-execute capture under this Python before any run side effects; "
                         "it must have vncdotool+Pillow (default: this interpreter)")
    args = ap.parse_args()
    if args.venv_python is not None:
        if not args.venv_python:
            ap.error("--venv-python must name an interpreter")
        # exec preserves the selected Python's exit/signal status and avoids a
        # second supervisor. Do not resolve symlinks: they identify the venv.
        command = [args.venv_python, str(Path(__file__).resolve()),
                   *interpreter_handoff_argv(sys.argv[1:])]
        try:
            os.execvp(args.venv_python, command)
        except OSError as exc:
            ap.error(f"cannot execute --venv-python {args.venv_python!r}: {exc}")


    env_file_pairs: list[str] = []
    if args.env_file is not None:
        try:
            env_file_pairs = parse_env_file(args.env_file)
        except (OSError, ValueError) as exc:
            ap.error(f"--env-file: {exc}")
    for kv in args.env:
        key, sep, value = kv.partition("=")
        if not sep or not ENV_NAME.fullmatch(key):
            ap.error(f"--env expects KEY=VALUE, got {kv!r}")
        if EMBEDDED_PAIR.search(value):
            ap.error(f"--env {kv!r} holds more than one KEY=VALUE pair; each --env is relayed "
                     f"as ONE variable, so this would set {key} to the whole remainder. Pass "
                     "one pair per --env, or use --env-file")
    # File first, CLI last: ss-slot-boot.sh resolves later assignments over earlier ones.
    emulator_env = env_file_pairs + list(args.env)

    repo = Path(__file__).resolve().parents[3]
    out = Path(args.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    times = [float(t) for t in args.schedule.split(",") if t.strip()]

    # The profile's declared live-paint rect joins the CLI --exclude-rects (#1370).
    # It is read from the profile and NOT exposed as a flag on purpose: the rect is
    # what lets this arm reach a PARK_LIVE pass, so it has to be a reviewed, measured
    # property of the arm, not something typed at the prompt for one run.
    profile_keys = resolved_profile_keys(repo, args.profile)
    live_rects = parse_live_rects(profile_keys.get("screen_live_rect", ""))
    mask_rects = list(args.exclude_rect) + [r for r in live_rects
                                            if r not in args.exclude_rect]
    # ARMING RECEIPT, printed whether or not a rect was found. A masking scheme that
    # is silently inert reads, in the log, exactly like one that is working.
    print(f"[visual] live-paint rect(s) from profile {args.profile}: "
          f"{live_rects or 'NONE DECLARED'}"
          f"{'' if live_rects else ' -- a repainting arm can only reach CHANGING'}",
          flush=True)

    # --gui is a launch setting, not a capture setting, and it is recorded in the manifest so a
    # watched frame series can never be compared against a headless one without the difference
    # being visible in the evidence directory.
    cmd = boot_command(repo, args.profile, args.timeout, emulator_env,
                       Path(args.prefs).resolve(), args.label, args.boot_arg, gui=args.gui)

    launcher_log = out / "launcher.out"
    t0 = time.monotonic()
    # Taken BEFORE the launch: the wrapper stamps its lease `start=$(date +%s)` after
    # this, so a lease with an earlier start cannot belong to this invocation.
    invocation_start = int(time.time())
    with launcher_log.open("wb") as fh:
        proc = subprocess.Popen(cmd, cwd=str(repo), stdout=fh, stderr=subprocess.STDOUT)

    manifest: dict[str, object] = {
        "label": args.label, "profile": args.profile, "prefs": args.prefs,
        "screen_expect": args.screen_expect or profile_keys.get("screen_expect") or None,
        "env": emulator_env, "env_file": str(args.env_file) if args.env_file else None,
        "boot_arg": args.boot_arg, "gui": bool(args.gui), "schedule": times,
        "pin_timeout_s": args.pin_timeout,
        "exclude_rects": [list(r) for r in mask_rects],
        "profile_live_rects": [list(r) for r in live_rects],
        "argv": cmd, "frames": [],
    }
    rundir = None
    identity: RunIdentity | None = None
    refusal: str | None = None
    try:
        identity = pin_own_run(args.label, proc.pid, invocation_start,
                               t0 + args.pin_timeout, proc=proc)
        manifest["pin_elapsed_s"] = round(time.monotonic() - t0, 2)
        rundir = identity.rundir
        manifest["rundir"] = str(rundir)
        manifest["run_identity"] = {"lease": str(identity.lease_path),
                                    "wrapper_pid": identity.wrapper_pid, "emu_pid": identity.emu_pid,
                                    "label": identity.label, "rundir": identity.rundir_text,
                                    "start": identity.start, "invocation_pid": proc.pid,
                                    "invocation_start": invocation_start}
        sys.path.insert(0, str(repo / "SheepShaver/e2e"))
        from sse2e import session  # noqa: E402

        transport = session.resolve_console_transport(boot_log=rundir / "boot.log")
        prefs = rundir / "prefs"
        port = None
        if transport == "vnc":
            # Host admission consumed some or all of the pin budget. VNC readiness
            # starts a fresh, short window after the authenticated lease appears.
            vnc_deadline = time.monotonic() + VNC_READY_TIMEOUT_S
            while time.monotonic() < vnc_deadline and port is None:
                if prefs.is_file():
                    value = pref_value(prefs, "vncport")
                    if value:
                        port = int(value)
                        break
                time.sleep(0.25)
            if port is None:
                raise RuntimeError(f"{prefs} never declared a vncport (is vncserver true in the template?)")
            manifest["vncport"] = port
        else:
            rpc_deadline = time.monotonic() + VNC_READY_TIMEOUT_S
            boot_log = rundir / "boot.log"
            while time.monotonic() < rpc_deadline:
                if boot_log.is_file() and "[RPC] C2.0 server listening" in boot_log.read_text(errors="replace"):
                    break
                time.sleep(0.25)
            else:
                raise RuntimeError(f"{boot_log} never published an RPC console endpoint")
        manifest["console_transport"] = transport
        # Schedule from the pinned run's usable console endpoint. Launch-relative
        # targets would collapse into one burst after a long --exclusive queue.
        capture_t0 = time.monotonic()
        manifest["schedule_origin"] = f"authenticated-run-{transport}-ready"
        manifest["schedule_origin_launch_s"] = round(capture_t0 - t0, 2)
        print(f"[visual] rundir={rundir} transport={transport}" + (f" vncport={port}" if port is not None else ""), flush=True)

        prev_digest = None
        for target in times:
            wait = capture_t0 + target - time.monotonic()
            if wait > 0:
                time.sleep(wait)
            if proc.poll() is not None:
                print(f"[visual] launcher exited before t={target}s", flush=True)
                break
            # The console endpoint belongs to the SLOT/run: once our lease is released a
            # successor in this slot can reuse it. So a frame is only
            # attributable while the pinned lease is still live, checked on BOTH
            # sides of the capture (a check only before it leaves the capture itself
            # unguarded). RunIdentityError propagates to the refusal handler below.
            state = run_state(identity, proc.pid)
            if state != "live":
                print(f"[visual] run {state} before t={target}s; no further frames",
                      flush=True)
                break
            elapsed = round(time.monotonic() - t0, 2)
            capture_elapsed = round(time.monotonic() - capture_t0, 2)
            png = out / f"t{int(target):03d}.png"
            record: dict[str, object] = {"target_s": target, "elapsed_s": elapsed,
                                         "capture_elapsed_s": capture_elapsed,
                                         "file": png.name}
            try:
                vnc = session.open_console_for_log(
                    rundir / "boot.log",
                    legacy_port=port,
                    expected_peer_pid=identity.emu_pid,
                    console_transport=transport,
                )
                try:
                    vnc.capture(str(png))
                finally:
                    if hasattr(vnc, "close"):
                        try:
                            vnc.close(shutdown_reactor=False)
                        except TypeError:
                            vnc.close()
                record.update(hash_frame(png.read_bytes(), mask_rects))
                record["bytes"] = png.stat().st_size
                # With rects armed the comparison basis is the masked hash --
                # that is the whole point -- but which basis was used is
                # recorded, never inferred from the presence of a flag.
                digest = record.get("region_sha256", record["sha256"])
                record["changed_since_previous"] = (prev_digest is None or digest != prev_digest)
                prev_digest = digest
                shown = f"sha={record['sha256'][:12]}"
                if "region_sha256" in record:
                    shown += (f" region={record['region_sha256'][:12]}"
                              f" hashed={record['region_hashed_pixel_fraction']:.4f}")
                print(f"[visual] capture+{capture_elapsed}s launch+{elapsed}s -> {png.name} {shown} "
                      f"changed={record['changed_since_previous']}", flush=True)
            except Exception as exc:                      # capture failure != blank guest
                record["error"] = f"{type(exc).__name__}: {exc}"
                print(f"[visual] capture+{capture_elapsed}s launch+{elapsed}s "
                      f"CAPTURE FAILED: {record['error']}", flush=True)
            try:
                after = run_state(identity, proc.pid)
            except RunIdentityError:
                discard_frame(record, png, "run identity lost during this capture")
                manifest["frames"].append(record)
                raise
            if after == "succeeded":
                # Our wrapper is gone and another run holds the slot: this frame
                # may be the successor's picture. Wrapper exit cannot restore
                # attribution lost during capture: refuse through cleanup and
                # verdict even when the launcher subsequently exits successfully.
                # "released" still keeps the frame: its lease remains ours, so
                # no successor could hold the port yet.
                discard_frame(record, png, "slot passed to a successor during this capture")
                manifest["frames"].append(record)
                raise RunIdentityError("slot lease rolled over to another run during this capture "
                                       "after this launch's wrapper exited")
            manifest["frames"].append(record)
            if after == "released":
                break
    except RunIdentityError as exc:
        refusal = str(exc)
        manifest["identity_refusal"] = refusal
        print(f"[visual] FATAL-HARNESS: run identity refused: {refusal}", flush=True)
    finally:
        proc.wait()
        manifest["launcher_exit"] = proc.returncode
        if refusal is None and identity is not None and not rundir_intact(identity):
            refusal = f"pinned run dir {identity.rundir} was replaced or relabelled before retention"
            manifest["identity_refusal"] = refusal
            print(f"[visual] FATAL-HARNESS: run identity refused: {refusal}", flush=True)
        if refusal is not None:
            # Same rule as #1877: when ownership cannot be proved, no run record is
            # published as this run's -- a copied boot.log would read as the
            # measurement of a run we cannot name.
            manifest["retained_run_files"] = f"withheld: identity refusal ({refusal})"
        elif rundir is not None:
            log = rundir / "boot.log"
            if log.is_file():
                manifest["boot_log_bytes"] = log.stat().st_size
            # Retention runs AFTER proc.wait(): the emulator has exited, so the
            # log is complete and nothing is still appending to it.
            if args.no_retain_logs:
                manifest["retained_run_files"] = "declined (--no-retain-logs)"
                print("[visual] NOT retaining run logs (--no-retain-logs): the evidence "
                      f"for this run stays only in {rundir}, which the slot prunes",
                      flush=True)
            else:
                retained = retain_run_files(rundir, out)
                manifest["retained_run_files"] = retained
                got = [r for r in retained if r["status"] in ("copied", "same-path")]
                print("[visual] retained -> " + (", ".join(
                    f"{r['name']} ({r.get('bytes', 0)} B)" for r in got) or "(nothing)"),
                    flush=True)
                for rec in retained:
                    if rec["status"] == "error":
                        print(f"[visual] WARNING: could not retain {rec['name']}: "
                              f"{rec['error']}", flush=True)
                if not any(r["name"] == "boot.log" and r["status"] in ("copied", "same-path")
                           for r in retained):
                    # Loud, because the frames alone are not the measurement.
                    print("[visual] WARNING: boot.log was NOT retained — this evidence "
                          "directory is NOT self-contained; the log is (for now) at "
                          f"{rundir / 'boot.log'}", flush=True)
        else:
            manifest["retained_run_files"] = "no rundir was ever resolved"
        (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
        print(f"[visual] manifest -> {out / 'manifest.json'}", flush=True)

    # CLASSIFY, don't just hash. Hashing frames answered "is the picture still
    # changing"; it never answered "park, bomb, or Finder?", so that question was
    # settled by a human opening PNGs. The capture and the verdict are one command
    # now, because a verdict that needs a second deliberate step is a verdict most
    # runs will not get. ss-screen-verdict.py owns the rules and is testable
    # offline against an archived manifest; this only invokes it.
    if refusal is not None:
        # 4 = INCONCLUSIVE in the shared 0/3/4 contract: a run we cannot name is
        # neither a pass nor a fail, and it must not reach the verdict at all.
        return 4
    return screen_verdict(out / "manifest.json", manifest.get("screen_expect"),
                          args.settle, args.profile)


def screen_verdict(manifest_path: Path, expect: str | None, settle: int,
                   profile: str | None = None) -> int:
    """Run ss-screen-verdict.py on a finished capture; return ITS exit code.

    The exit code propagates deliberately: 0/3/4 is the same PASS/FAIL/INCONCLUSIVE
    contract ss-slot-boot.sh's BOOT-VERDICT uses, so a caller can gate on this run
    exactly as it already gates on a log-asserted one.
    """
    tool = Path(__file__).resolve().parents[1] / "core/ss-screen-verdict.py"
    cmd = [sys.executable, str(tool), str(manifest_path), "--settle", str(settle)]
    if expect:
        cmd += ["--expect", expect]
    # Pass the profile so the verdict tool can REFUSE on profiles where the pixel
    # verdict has been measured to be noise. Without this the caller silently gets
    # a number that reads authoritative and is not.
    if profile:
        cmd += ["--profile", profile]
    proc = subprocess.run(cmd)
    return proc.returncode


if __name__ == "__main__":
    _rc = main()
    # HARD EXIT, on purpose. Each capture calls vnc.close(shutdown_reactor=False)
    # so the next frame can reconnect on the same reactor; that leaves a NON-DAEMON
    # twisted reactor thread alive, and a plain SystemExit then blocks forever
    # waiting to join it. The symptom is the worst possible one for this tool: every
    # frame captured, the verdict computed and printed, and the process never exits
    # -- so `SCREEN-VERDICT` scrolls past but the 0/3/4 exit code never arrives and
    # any caller gating on it (CI, a wrapper, `cmd | tail`) hangs indefinitely.
    # Measured 2026-09-11: alive 12 min after writing manifest.json, no emulator left.
    # The work is complete and flushed by here, so skipping interpreter teardown
    # costs nothing and is the only thing that reliably reclaims the exit code.
    sys.stdout.flush()
    sys.stderr.flush()
    os._exit(_rc)
